#!/usr/bin/env python3
"""
Generate offline NOAA harmonic tide & US 3-digit ZIP lookup headers for nuvihome Tides:
  - apps/examples/nuvihome/tides_stations.h
  - apps/examples/nuvihome/tides_harmonics_data.h
  - apps/examples/nuvihome/tides_zips.h

Also saves ground-truth NOAA hilo predictions for 5 verification stations on
2026-12-28 and 2026-06-21 to --ref-out (optional, e.g. /tmp/noaa_ref.json).

Public data sources:
  - NOAA CO-OPS MDAPI (stations, harcon, datums)
  - Public US ZIP centroid CSV (averaged per 3-digit prefix 005..999)
"""

import argparse
import csv
import io
import json
import os
import re
import sys
import urllib.error
import urllib.request
from concurrent.futures import ThreadPoolExecutor, as_completed

NOAA_MDAPI = "https://api.tidesandcurrents.noaa.gov/mdapi/prod/webapi"
NOAA_DATA = "https://api.tidesandcurrents.noaa.gov/api/prod/datagetter"

# Public US ZIP CSV mirrors (tried in order)
ZIP_URLS = [
    "https://gist.githubusercontent.com/erichurst/7882666/raw/US%20Zip%20Codes%20from%202013%20Government%20Data",
    "https://raw.githubusercontent.com/scpike/us_state_county_zip/master/geo-data.csv",
]

# Standard 37 NOAA constituent names in exact NOAA order (number 1..37)
NOAA_37 = [
    "M2", "S2", "N2", "K1", "M4", "O1", "M6", "MK3", "S4", "MN4",
    "NU2", "S6", "MU2", "2N2", "OO1", "LAM2", "S1", "M1", "J1", "MM",
    "SSA", "SA", "MSF", "MF", "RHO", "Q1", "T2", "R2", "2Q1", "P1",
    "2SM2", "M3", "L2", "2MK3", "K2", "M8", "MS4",
]

REF_STATIONS = ["9414290", "8518750", "9447130", "8443970", "8723214"]
REF_DATES = [("20261228", "20261229"), ("20260621", "20260622")]


def http_get(url, timeout=20):
    req = urllib.request.Request(url, headers={"User-Agent": "nuvi-nuttx-tides-gen/1.0"})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.read().decode("utf-8", errors="replace")


def parse_existing_stations(path):
    """Read (id, name, st, lat100, lon100) tuples from existing tides_stations.h."""
    pat = re.compile(
        r'\{\s*"([0-9A-Za-z]+)"\s*,\s*"([^"]*)"\s*,\s*"([^"]*)"\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*\}'
    )
    out = []
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            m = pat.search(line)
            if m:
                out.append((m.group(1), m.group(2), m.group(3), int(m.group(4)), int(m.group(5))))
    return out


def fetch_station_harm(entry):
    sid, name, st, lat100, lon100 = entry
    try:
        hc_raw = http_get(f"{NOAA_MDAPI}/stations/{sid}/harcon.json?units=english")
        hc = json.loads(hc_raw)
        c_list = hc.get("HarmonicConstituents") or []
        if not c_list:
            return None

        amps = [0] * 37
        phases = [0] * 37
        speeds = {}
        nonzero = 0
        for c in c_list:
            num = int(c.get("number", 0))
            if 1 <= num <= 37:
                amp = float(c.get("amplitude") or 0.0)
                ph = float(c.get("phase_GMT") or 0.0) % 360.0
                spd = float(c.get("speed") or 0.0)
                speeds[num] = (c.get("name", ""), spd)
                a_i = max(0, min(65535, int(round(amp * 1000.0))))
                p_i = int(round(ph * 10.0)) % 3600
                amps[num - 1] = a_i
                phases[num - 1] = p_i
                if a_i > 0:
                    nonzero += 1

        if nonzero < 4:
            return None

        dt_raw = http_get(f"{NOAA_MDAPI}/stations/{sid}/datums.json?units=english")
        dt = json.loads(dt_raw)
        dmap = {}
        for d in dt.get("datums") or []:
            nm = d.get("name")
            val = d.get("value")
            if nm and val is not None:
                try:
                    dmap[nm] = float(val)
                except ValueError:
                    pass

        if "MLLW" not in dmap:
            return None
        if "MSL" in dmap:
            z0 = dmap["MSL"] - dmap["MLLW"]
        elif "MTL" in dmap:
            z0 = dmap["MTL"] - dmap["MLLW"]
        else:
            return None

        z0_i = max(-32768, min(32767, int(round(z0 * 1000.0))))
        return {
            "id": sid,
            "name": name,
            "st": st,
            "lat100": lat100,
            "lon100": lon100,
            "z0_x1000": z0_i,
            "amps": amps,
            "phases": phases,
            "speeds": speeds,
        }
    except Exception as e:
        return {"error": f"{sid}: {e}"}


def fetch_zip3_table():
    last_err = None
    for url in ZIP_URLS:
        try:
            text = http_get(url, timeout=30)
            reader = csv.DictReader(io.StringIO(text))
            buckets = {}
            total = 0
            for row in reader:
                norm = {k.strip().lower(): (v.strip() if v else "") for k, v in row.items() if k}
                z = norm.get("zip") or norm.get("zipcode") or ""
                lat_s = norm.get("lat") or norm.get("latitude") or ""
                lon_s = norm.get("lng") or norm.get("lon") or norm.get("longitude") or ""
                if not z or not lat_s or not lon_s:
                    continue
                digits = "".join(ch for ch in z if ch.isdigit())
                if not digits:
                    continue
                znum = int(digits)
                if not (500 <= znum <= 99999):
                    continue
                try:
                    lat = float(lat_s)
                    lon = float(lon_s)
                except ValueError:
                    continue
                if not (-90.0 <= lat <= 90.0 and -180.0 <= lon <= 180.0):
                    continue
                p3 = znum // 100
                if 0 <= p3 <= 999:
                    s_lat, s_lon, cnt = buckets.get(p3, (0.0, 0.0, 0))
                    buckets[p3] = (s_lat + lat, s_lon + lon, cnt + 1)
                    total += 1
            if total >= 25000 and len(buckets) >= 800:
                table = [(0, 0)] * 1000
                for p3, (s_lat, s_lon, cnt) in buckets.items():
                    table[p3] = (int(round((s_lat / cnt) * 100.0)), int(round((s_lon / cnt) * 100.0)))
                print(f"ZIPs: {total} records -> {len(buckets)} 3-digit prefixes from {url}")
                return table
            last_err = f"insufficient rows ({total}, {len(buckets)} prefixes) from {url}"
        except Exception as e:
            last_err = f"{url}: {e}"
    raise RuntimeError(f"Failed to fetch US ZIP CSV: {last_err}")


def fetch_noaa_ref(out_path):
    refs = {}
    for sid in REF_STATIONS:
        refs[sid] = {}
        for d0, d1 in REF_DATES:
            url = (
                f"{NOAA_DATA}?station={sid}&product=predictions&datum=MLLW"
                f"&interval=hilo&units=english&time_zone=gmt"
                f"&begin_date={d0}&end_date={d1}&format=json"
            )
            data = json.loads(http_get(url))
            refs[sid][d0] = data.get("predictions") or []
            print(f"ref {sid} {d0}: {len(refs[sid][d0])} hilo points")
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(refs, f, indent=2)


def write_stations_h(path, stations):
    with open(path, "w", encoding="utf-8") as f:
        f.write("""/****************************************************************************
 * apps/examples/nuvihome/tides_stations.h
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Active NOAA CO-OPS coastal tide prediction & water-level stations with
 * verified offline harmonic constituents and MLLW datum offset.
 * Generated by tools/gen_tides_data.py from api.tidesandcurrents.noaa.gov.
 ****************************************************************************/

#ifndef __APPS_EXAMPLES_NUVIHOME_TIDES_STATIONS_H
#define __APPS_EXAMPLES_NUVIHOME_TIDES_STATIONS_H

#include <stdint.h>

struct tide_station_s
{
  char    id[8];     /* 7-char NOAA CO-OPS station ID */
  char    name[24];  /* clean ASCII station name */
  char    st[3];     /* 2-char state/territory code */
  int16_t lat100;    /* latitude * 100 */
  int16_t lon100;    /* longitude * 100 */
};

static const struct tide_station_s g_noaa_stations[] =
{
""")
        for s in stations:
            nm = s["name"].replace('"', "'")[:23]
            st = s["st"].replace('"', "")[:2]
            f.write(
                f'  {{ "{s["id"]}", "{nm}", "{st}", {s["lat100"]:5d}, {s["lon100"]:6d} }},\n'
            )
        f.write("""};

#define NUVI_NOAA_STATION_COUNT \\
  ((int)(sizeof(g_noaa_stations) / sizeof(g_noaa_stations[0])))

#endif /* __APPS_EXAMPLES_NUVIHOME_TIDES_STATIONS_H */
""")


def write_harmonics_data_h(path, stations):
    with open(path, "w", encoding="utf-8") as f:
        f.write("""/****************************************************************************
 * apps/examples/nuvihome/tides_harmonics_data.h
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * NOAA CO-OPS 37-constituent harmonic tables (amp in 0.001 ft, Greenwich
 * phase kappa' in 0.1 deg, MSL/MTL-MLLW offset z0 in 0.001 ft), aligned
 * 1:1 with g_noaa_stations[].
 * Generated by tools/gen_tides_data.py from api.tidesandcurrents.noaa.gov.
 ****************************************************************************/

#ifndef __APPS_EXAMPLES_NUVIHOME_TIDES_HARMONICS_DATA_H
#define __APPS_EXAMPLES_NUVIHOME_TIDES_HARMONICS_DATA_H

#include <stdint.h>

#define TIDE_NUM_CONSTITUENTS 37

struct tide_harm_rec_s
{
  int16_t  z0_x1000;
  uint16_t amp[TIDE_NUM_CONSTITUENTS];
  uint16_t phase[TIDE_NUM_CONSTITUENTS];
};

static const struct tide_harm_rec_s g_noaa_harm[] =
{
""")
        for s in stations:
            f.write(f'  {{ /* {s["id"]} {s["name"][:18]} */\n')
            f.write(f'    {s["z0_x1000"]},\n')
            f.write("    { ")
            for i, a in enumerate(s["amps"]):
                f.write(f"{a}")
                if i < 36:
                    f.write(", " if (i % 12 != 11) else ",\n      ")
            f.write(" },\n")
            f.write("    { ")
            for i, p in enumerate(s["phases"]):
                f.write(f"{p}")
                if i < 36:
                    f.write(", " if (i % 12 != 11) else ",\n      ")
            f.write(" }\n  },\n")
        f.write("""};

#endif /* __APPS_EXAMPLES_NUVIHOME_TIDES_HARMONICS_DATA_H */
""")


def write_zips_h(path, table):
    with open(path, "w", encoding="utf-8") as f:
        f.write("""/****************************************************************************
 * apps/examples/nuvihome/tides_zips.h
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * US 3-digit ZIP prefix centroids (lat*100, lon*100). {0, 0} = unassigned.
 * Generated by tools/gen_tides_data.py from public US ZIP data.
 ****************************************************************************/

#ifndef __APPS_EXAMPLES_NUVIHOME_TIDES_ZIPS_H
#define __APPS_EXAMPLES_NUVIHOME_TIDES_ZIPS_H

#include <stdint.h>

static const int16_t g_zip3_ll[1000][2] =
{
""")
        for i in range(0, 1000, 5):
            chunk = ", ".join(f"{{{table[j][0]:5d},{table[j][1]:6d}}}" for j in range(i, i + 5))
            f.write(f"  {chunk}, /* {i:03d}-{i+4:03d} */\n")
        f.write("""};

#endif /* __APPS_EXAMPLES_NUVIHOME_TIDES_ZIPS_H */
""")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", default="apps/examples/nuvihome")
    ap.add_argument("--ref-out", default="")
    ap.add_argument("--print-speeds", action="store_true")
    args = ap.parse_args()

    stations_path = os.path.join(args.out_dir, "tides_stations.h")
    existing = parse_existing_stations(stations_path)
    print(f"Loaded {len(existing)} existing stations from {stations_path}")

    results = []
    errors = 0
    skipped = 0
    speeds_ref = {}
    with ThreadPoolExecutor(max_workers=12) as ex:
        futs = {ex.submit(fetch_station_harm, e): e for e in existing}
        for fut in as_completed(futs):
            r = fut.result()
            if r is None:
                skipped += 1
            elif "error" in r:
                errors += 1
                if errors <= 10:
                    print("ERR:", r["error"], file=sys.stderr)
            else:
                results.append(r)
                if len(r["speeds"]) > len(speeds_ref):
                    speeds_ref = r["speeds"]

    results.sort(key=lambda s: s["id"])
    print(f"Kept {len(results)} stations with full harmonics+datum (skipped {skipped}, errors {errors})")
    if len(results) < 100:
        raise RuntimeError(f"Too few stations kept ({len(results)})")

    if args.print_speeds:
        for i in range(1, 38):
            nm, spd = speeds_ref.get(i, ("?", 0.0))
            print(f"  {i:2d}: {nm:<6s} {spd:.7f} deg/hr")

    zip_table = fetch_zip3_table()

    write_stations_h(stations_path, results)
    write_harmonics_data_h(os.path.join(args.out_dir, "tides_harmonics_data.h"), results)
    write_zips_h(os.path.join(args.out_dir, "tides_zips.h"), zip_table)

    # Check raw table sizes
    rec_bytes = 2 + 37 * 2 + 37 * 2
    print(f"Estimated flash footprint: harmonics={len(results)*rec_bytes} B, zips=4000 B, total={len(results)*rec_bytes + 4000} B")

    if args.ref_out:
        fetch_noaa_ref(args.ref_out)


if __name__ == "__main__":
    main()
