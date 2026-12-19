#!/usr/bin/env python3
"""Analyse a nuvi 1390 power test log (/mnt/garmin/powerlog.txt, written by the launcher's Power test).

The unit has no current sensor; the load is estimated from the battery's discharge:
  1. per phase, a least-squares slope of the battery voltage (30 s means, first SETTLE s of the phase dropped,
     as the voltage needs a while to settle after a load step),
  2. the slope converted to state of charge with the mV -> % curve (same as sta206x_power.c; extended past
     its ends, see pct()) and to current
     with the battery capacity: I = d(%)/dt / 100 * C.  C is an ASSUMPTION (--cap, default 1250 mAh: nüvi 13xx
     packs are about 1100-1250 mAh, Garmin rates the 1300 series "up to 4 hours"); currents scale with it,
     the relative savings do not,
  3. every feature phase (B..F) compared with the baseline phases (A) right before and after it - the test
     interleaves A x A y A ..., so the battery curve's slope changes little between neighbours,
     as the ratio of the mV/h slopes (neighbours share the state of charge, so the open-circuit curve's dV/dQ
     cancels; the table is only used for the baseline's absolute current, with a smoothed derivative),
  4. a second estimate from the voltage steps at the phase switches ("# step" lines): a load change dI moves
     the voltage by dI * R_int.  R_int is fitted to the method-3 deltas of all phases (least squares).

Phases: A baseline (screen on, GPS on, CPU idle on), B CPU idle off, C GPS off, D backlight off, E backlight +
LCD controller off, F minimal (dark, LCD off, GPS off), W warm-up (ignored).  Samples with ext=1 (USB power)
or ok=0 are dropped, and so is any phase that saw external power.

Usage: powerlog1390.py powerlog.txt [--cap MAH] [--settle S] [--min-points N] [--per-phase]
Get the log: USB drive mode (copy powerlog.txt), or `tools/nuvimon nsh "cat /mnt/garmin/powerlog.txt"` for short
logs (the console drops data on big outputs).
"""
import argparse
import math
import re
import statistics
import sys

TABLE = [(3300, 0), (3450, 5), (3550, 10), (3640, 20), (3700, 35), (3750, 50), (3810, 65), (3880, 80),
         (3960, 92), (4050, 100)]          # same curve as mv_to_pct() in sta206x_power.c
NAMES = {"A": "baseline (screen on, GPS on, CPU idle on)", "B": "CPU idle (WFI) off", "C": "GPS off",
         "D": "backlight off", "E": "backlight + LCD controller off", "F": "minimal (dark, LCD off, GPS off)"}


def pct(mv):
    """The curve, linear between points (fractional %), NOT clamped: above the top point and below the
    bottom one the end segments are extended, so slopes stay non-zero there."""
    if mv <= TABLE[1][0]:
        (m0, p0), (m1, p1) = TABLE[0], TABLE[1]
    elif mv >= TABLE[-2][0]:
        (m0, p0), (m1, p1) = TABLE[-2], TABLE[-1]
    else:
        for (m0, p0), (m1, p1) in zip(TABLE, TABLE[1:]):
            if mv <= m1:
                break
    return p0 + (mv - m0) * (p1 - p0) / (m1 - m0)


def dpct(mv, w=50.0):
    """Smoothed slope of the table (%/mV): a central difference over +-w mV.  The table's own derivative jumps
    at every knot (0.05 .. 0.34 %/mV), and the loaded voltage of two phases can sit in different segments."""
    return (pct(mv + w) - pct(mv - w)) / (2 * w)


def linfit(xs, ys):
    """Slope, its standard error, intercept."""
    n = len(xs)
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    if sxx == 0:
        return 0.0, float("inf"), my
    b = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx
    a = my - b * mx
    if n > 2:
        s2 = sum((y - a - b * x) ** 2 for x, y in zip(xs, ys)) / (n - 2)
        se = math.sqrt(s2 / sxx)
    else:
        se = float("inf")
    return b, se, a


def parse(path):
    occ = []          # phase occurrences in order: dict(ph, cyc, rows=[(t, pt, mv)], invalid)
    steps = []        # (t, from, to, pre, post)
    cur = None
    kv = re.compile(r"(\w+)=([-\w.:]+)")
    with open(path, "r", errors="replace") as f:
        for line in f:
            line = line.strip()
            if line.startswith("# powertest start"):
                cur = None
                continue
            if line.startswith("# step"):
                d = dict(kv.findall(line))
                if d.get("ext") == "0":
                    steps.append((int(d["t"]), d["from"], d["to"], float(d["pre"]), float(d["post"])))
                continue
            if line.startswith("# phase end"):
                d = dict(kv.findall(line))
                if cur is not None and d.get("invalid") == "1":
                    cur["invalid"] = True
                continue
            if line.startswith("#") or not line.startswith("t="):
                continue
            d = dict(kv.findall(line))
            try:
                t, pt, ph, cyc = int(d["t"]), int(d["pt"]), d["ph"], int(d["cyc"])
                mv = float(d["mv"])
            except (KeyError, ValueError):
                continue
            if cur is None or cur["ph"] != ph or cur["cyc"] != cyc or pt < cur["last_pt"]:
                cur = {"ph": ph, "cyc": cyc, "rows": [], "invalid": False, "last_pt": -1}
                occ.append(cur)
            cur["last_pt"] = pt
            if d.get("ext") != "0" or d.get("ok") != "1":
                cur["invalid"] = cur["invalid"] or d.get("ext") != "0"
                if d.get("ok") != "1":
                    continue
            cur["rows"].append((t, pt, mv))
    return occ, steps


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("log")
    ap.add_argument("--cap", type=float, default=1250.0, help="battery capacity in mAh (assumption)")
    ap.add_argument("--settle", type=int, default=120, help="seconds dropped at the start of each phase")
    ap.add_argument("--min-points", type=int, default=6, help="min. 30 s points per phase for a slope")
    ap.add_argument("--per-phase", action="store_true", help="print every phase occurrence")
    a = ap.parse_args()

    occ, steps = parse(a.log)
    fits = []
    for o in occ:
        if o["ph"] == "W" or o["invalid"]:
            continue
        rows = [r for r in o["rows"] if r[1] >= a.settle]
        if len(rows) < a.min_points:
            continue
        ts = [r[0] / 3600.0 for r in rows]
        mvs = [r[2] for r in rows]
        bmv, semv, _ = linfit(ts, mvs)
        mvm = sum(mvs) / len(mvs)
        k = dpct(mvm) / 100 * a.cap                              # mAh per mV at this voltage
        o.update(mv_h=bmv, mv_h_se=semv, ma=-bmv * k, ma_se=semv * k, mv_mean=mvm, t_mid=sum(ts) / len(ts))
        fits.append(o)

    if not fits:
        sys.exit("no usable phases (on battery, >= %d points after %d s settling)" % (a.min_points, a.settle))

    if a.per_phase:
        print("phase occurrences (slope after %d s settling):" % a.settle)
        for o in fits:
            print("  cyc %d %s  t=%5.2f h  %6.1f mV  %7.1f +- %5.1f mV/h  %6.0f +- %4.0f mA"
                  % (o["cyc"], o["ph"], o["t_mid"], o["mv_mean"], o["mv_h"], o["mv_h_se"], o["ma"], o["ma_se"]))
        print()

    # Method 3: each feature phase vs. the baseline phases around it
    deltas = {p: [] for p in "BCDEF"}
    ratios = {p: [] for p in "BCDEF"}
    absol = {p: [] for p in "ABCDEF"}
    for i, o in enumerate(fits):
        absol[o["ph"]].append(o["ma"])
        if o["ph"] == "A":
            continue
        # Neighbours are at almost the same state of charge, so the open-circuit curve's dV/dQ is the same for
        # both: the ratio of the mV/h slopes is the current ratio, with no table involved (the table only gives
        # the baseline's absolute current).
        nb = [fits[j] for j in (i - 1, i + 1)
              if 0 <= j < len(fits) and fits[j]["ph"] == "A" and abs(fits[j]["t_mid"] - o["t_mid"]) < 1.0]
        if nb:
            s_a = sum(n["mv_h"] for n in nb) / len(nb)
            if s_a < 0:
                r = o["mv_h"] / s_a
                i_a = sum(n["ma"] for n in nb) / len(nb)
                deltas[o["ph"]].append((r - 1) * i_a)
                ratios[o["ph"]].append(r)

    base = statistics.mean(absol["A"]) if absol["A"] else float("nan")
    print("Estimated battery current per phase (capacity %.0f mAh assumed; scale currents by C/%.0f):"
          % (a.cap, a.cap))
    print("  %-44s %5s %8s %22s %9s" % ("phase", "n", "mean mA", "vs. neighbouring A (mA)", "saving"))
    for p in "ABCDEF":
        v = absol[p]
        if not v:
            print("  %s %-42s %5d" % (p, NAMES[p], 0))
            continue
        m = statistics.mean(v)
        if p == "A":
            print("  %s %-42s %5d %8.0f" % (p, NAMES[p], len(v), m))
            continue
        d = deltas[p]
        if d:
            dm = statistics.mean(d)
            de = statistics.stdev(d) / math.sqrt(len(d)) if len(d) > 1 else float("nan")
            sav = (1 - statistics.mean(ratios[p])) * 100
            print("  %s %-42s %5d %8.0f %+12.0f +- %-6.0f %+8.0f%%" % (p, NAMES[p], len(v), m, dm, de, sav))
        else:
            print("  %s %-42s %5d %8.0f %22s" % (p, NAMES[p], len(v), m, "(no neighbour A)"))

    # Method 4: voltage steps at the switches, R_int fitted over all phases
    if steps:
        sd = {}
        for t, f, to, pre, post in steps:
            if f == "A" and to in "BCDEF":
                sd.setdefault(to, []).append(post - pre)        # A -> X: +dV when X draws less
            elif to == "A" and f in "BCDEF":
                sd.setdefault(f, []).append(pre - post)         # X -> A: same sign convention
        print()
        print("Voltage steps at phase switches (mV, + = phase draws less than A):")
        # R_int: least squares through the origin over every phase with both estimates (dV = -dI * R)
        r_int = None
        pairs = [(statistics.mean(sd[p]), statistics.mean(deltas[p])) for p in "BCDEF" if sd.get(p) and deltas[p]]
        sxy = sum(-dv * di for dv, di in pairs)
        sxx = sum(di * di for _, di in pairs)
        if sxx > 0 and sxy > 0:
            r_int = sxy / sxx                                     # ohm (mV / mA)
        for p in "BCDEF":
            v = sd.get(p)
            if not v:
                continue
            m = statistics.mean(v)
            e = statistics.stdev(v) / math.sqrt(len(v)) if len(v) > 1 else float("nan")
            extra = ("  -> %+.0f mA with R_int %.2f ohm" % (-m / r_int, r_int)) if r_int else ""
            print("  %s %-42s n=%-3d %+6.1f +- %4.1f%s" % (p, NAMES[p], len(v), m, e, extra))
        if r_int is None:
            print("  (no R_int calibration: needs phases in both methods)")
        print("  ADC resolution 5.86 mV/LSB, 16 samples per 5 s reading: steps below ~2 mV are noise.")

    print()
    print("Notes: slopes use 30 s means after %d s settling; the mV->%% table is coarse, so absolute mA are"
          " +-30%% at best;" % a.settle)
    print("comparisons with the neighbouring baseline are the reliable numbers.  Log: %d phase occurrences"
          " used of %d." % (len(fits), len(occ)))


if __name__ == "__main__":
    main()
