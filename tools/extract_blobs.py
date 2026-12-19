#!/usr/bin/env python3
"""Extract non-redistributable coprocessor blobs locally from Garmin's official firmware.

Nothing proprietary from Garmin/MediaTek/ST/CSR is distributed in this repository.
This script parses the user's own official Garmin .gcd update file (or unpacked
System Software binary) and writes the required blobs under blobs/<device>/
(gitignored) with strict SHA-256 verification.

Examples:
  # nuvi 52 (HWID 1613, sw 4.00) -> blobs/nuvi52/{fw_all.bin, gps_dsp.bin}
  python3 tools/extract_blobs.py --device 52 [--gcd nuvix2andx4_GCDFile__400.gcd]

  # nuvi 1390 (HWID 972, sw 6.30, NOT -MTK) -> blobs/nuvi1390/{fw_02bd.bin, gpsA.bin, gpsB.bin, bc5ps.bin}
  python3 tools/extract_blobs.py --device 1390 --gcd nuvi13xxand14xxseries_GCDFile__630.gcd
  python3 tools/extract_blobs.py --device 1390 --fw  fw_02bd_67f9b.bin
"""
import argparse
import hashlib
import os
import struct
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FW_ALL_RECORD = 0x02BD

# ---- nuvi 52 (HWID 1613, sw 4.00) ----
N52_URL = "https://download.garmin.com/software/nuvix2andx4_GCDFile__400.gcd"
N52_GCD_SHA = "1c96daeec53a3f49f7182338f129120f50162f3474756a02f87a80e502f6e857"
N52_FW_SHA = "c48855628d3fc7264c2840064eeee0ef7844bb09112bbf8e77dfb3c3aae24c6b"
N52_DSP_SHA = "436346fbbf59ea940cbc04dfaf8142fd7b4dce7d50790d6778bf228ad591a9cd"
N52_LOAD = 0x10032000
N52_DSP_ADDR, N52_DSP_LEN = 0x1050A998, 0x7FFC   # GPS DSP image inside fw_all (load address, length)

# ---- nuvi 1390 (HWID 972, sw 6.30, non-MTK) ----
N1390_FW_SHA = "9a8cb54768176201ca42f5a91ae223e646293217cf2f7c5df3651ca62438403f"
N1390_GPSA_OFF, N1390_GPSA_LEN = 0x87A2F0, 0xBB2C   # GPS coprocessor images: file offset, length
N1390_GPSA_SHA = "a515e9947066927d09d36654ed03d6aca339d7f45c1d73815a45f7f755d34e54"
N1390_GPSB_OFF, N1390_GPSB_LEN = 0x885E1C, 0xB298
N1390_GPSB_SHA = "d9a174f2b1178ea44b519ab1762ca7f6bffada6bd6d6825527d61998d5db78df"
N1390_BASE = 0x60000
# Location of the nuvi 13xx RoadTunes PS key table in fw_02bd (link address, length in words)
N1390_PS_TABLE, N1390_PS_LIMIT = 0x7C412E, 0x191
N1390_PS_SHA = "85496181517c0cc39eabb5ad26a0770c95a84148913de18432344fc1ffe770e8"
N1390_PS_KEEP = [
    0x03CC, 0x041F, 0x0420, 0x0421, 0x0422, 0x00EF, 0x00F2, 0x01AB, 0x01B0,
    0x0202, 0x0229, 0x0192, 0x024D, 0x028E, 0x028C, 0x028F, 0x0296, 0x029B,
    0x029F, 0x02A0, 0x02A2, 0x01DB, 0x01D9, 0x028A, 0x0293, 0x0209, 0x03B2,
    0x00F6, 0x01B9, 0x01E8, 0x01E9, 0x01F3, 0x0294, 0x0295, 0x212D, 0x212E,
]


def gcd_records(d):
    if d[:8] != b"GARMINd\x00":
        sys.exit("extract_blobs: not a Garmin GCD file")
    i = 8
    while i + 4 <= len(d):
        t, n = struct.unpack_from("<HH", d, i)
        yield t, d[i + 4:i + 4 + n]
        i += 4 + n
        if t == 0xFFFF:
            return


def sha256(b):
    return hashlib.sha256(b).hexdigest()


def write_checked(outdir, name, data, expected_sha):
    got = sha256(data)
    if expected_sha and got != expected_sha:
        sys.exit(f"extract_blobs: {name} SHA-256 mismatch (got {got}, expected {expected_sha})")
    os.makedirs(outdir, exist_ok=True)
    path = os.path.join(outdir, name)
    with open(path, "wb") as f:
        f.write(data)
    print(f"wrote {path} ({len(data)} bytes, sha256 {got[:16]}...)")


def extract_52(args):
    outdir = args.out or os.path.join(ROOT, "blobs", "nuvi52")
    if args.fw:
        fw = open(args.fw, "rb").read()
    else:
        if args.gcd:
            gcd = open(args.gcd, "rb").read()
        else:
            print("downloading", N52_URL)
            req = urllib.request.Request(N52_URL, headers={"User-Agent": "nuvi-nuttx/extract_blobs"})
            gcd = urllib.request.urlopen(req, timeout=120).read()
        if sha256(gcd) != N52_GCD_SHA:
            sys.exit("extract_blobs: unexpected nuvi 52 GCD file (SHA-256 mismatch)")
        fw = b"".join(data for t, data in gcd_records(gcd) if t == FW_ALL_RECORD)

    write_checked(outdir, "fw_all.bin", fw, N52_FW_SHA)
    dsp = fw[N52_DSP_ADDR - N52_LOAD:N52_DSP_ADDR - N52_LOAD + N52_DSP_LEN]
    write_checked(outdir, "gps_dsp.bin", dsp, N52_DSP_SHA)


def extract_1390_ps(fw):
    u16 = lambda a: struct.unpack_from("<H", fw, a - N1390_BASE)[0]
    recs, i = {}, 0
    while i < N1390_PS_LIMIT:
        k, n = u16(N1390_PS_TABLE + 2 * i), u16(N1390_PS_TABLE + 2 * i + 2)
        if n == 0 or n > 100:
            sys.exit("extract_blobs: unexpected BC5 PS table layout (wrong firmware?)")
        recs.setdefault(k, [u16(N1390_PS_TABLE + 2 * i + 4 + 2 * j) for j in range(n)])
        i += 2 + n
    if recs.get(0x001D) != [0x2410] or bytes(c & 0xFF for c in recs[0x02A0][:9]) != b"RoadTunes":
        sys.exit("extract_blobs: BC5 PS table sanity check failed")
    blob = bytearray()
    for k in N1390_PS_KEEP:
        v = recs[k]
        blob += struct.pack("<HH", k, len(v)) + struct.pack(f"<{len(v)}H", *v)
    blob += struct.pack("<HH", 0, 0)
    return bytes(blob)


def extract_1390(args):
    outdir = args.out or os.path.join(ROOT, "blobs", "nuvi1390")
    if args.fw:
        fw = open(args.fw, "rb").read()
    elif args.gcd:
        gcd = open(args.gcd, "rb").read()
        fw = b"".join(data for t, data in gcd_records(gcd) if t == FW_ALL_RECORD)
    else:
        sys.exit("extract_blobs: --device 1390 requires --gcd FILE (HWID 972, non-MTK) or --fw FILE")

    write_checked(outdir, "fw_02bd.bin", fw, N1390_FW_SHA)
    gps_a = fw[N1390_GPSA_OFF:N1390_GPSA_OFF + N1390_GPSA_LEN]
    gps_b = fw[N1390_GPSB_OFF:N1390_GPSB_OFF + N1390_GPSB_LEN]
    bc5ps = extract_1390_ps(fw)
    write_checked(outdir, "gpsA.bin", gps_a, N1390_GPSA_SHA)
    write_checked(outdir, "gpsB.bin", gps_b, N1390_GPSB_SHA)
    write_checked(outdir, "bc5ps.bin", bc5ps, N1390_PS_SHA)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--device", required=True, choices=["52", "1390"])
    ap.add_argument("--gcd", help="path to official Garmin .gcd file")
    ap.add_argument("--fw", help="path to already-extracted System Software binary (record 0x02bd)")
    ap.add_argument("--out", help="output directory (default blobs/nuvi52 or blobs/nuvi1390)")
    args = ap.parse_args()
    if args.device == "52":
        extract_52(args)
    else:
        extract_1390(args)


if __name__ == "__main__":
    main()
