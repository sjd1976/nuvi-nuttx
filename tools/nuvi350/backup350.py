#!/usr/bin/env python3
"""Back up the firmware area (NAND blocks 0x00..0x68, 13 MB) of a nuvi 350, and check such a backup.  Read-only.

  backup350.py read OUT.bin     read the area twice, compare, check, write OUT.bin (must not exist)
  backup350.py check FILE.bin   check a file only, no unit needed

The unit must be in its USB monitor (SD card loader): nuvimon.py --device 350 version answers with "nuvi350 ...".
Loads baremetal/nuvi350/ramprog/nandprobe.bin into RAM, which has only read commands for the flash.  About 2 minutes.
The file holds settings and serial numbers of the unit: keep it private.

Layout: from the region tables in Garmin's 6.20 update file (see docs/nuvi350_200.md).  The check compares the boot
block and the main software with the ones in that file, so a wrong layout or a misread chip is noticed."""
import argparse, hashlib, os, pathlib, struct, sys, time, zlib

import backup200 as b2

BLK, COUNT = b2.BLK, 0x69
SIZE, BASE = COUNT * BLK, 0x10040000
REGIONS = [(0x2B, 0x00, 0x03), (0x05, 0x04, 0x05), (0x10, 0x06, 0x07), (0x22, 0x08, 0x08), (0x0F, 0x09, 0x09),
           (0x29, 0x0A, 0x19), (0x2D, 0x1A, 0x1A), (0x0E, 0x1B, 0x68)]
HWID, VER = 476, 620
# region: (link base, length, sha256) of the 6.20 images
STOCK = {0x05: (0x10000000, 141040, "5681268ecff096e75fa4f909b812382d6055c2d7db36721199200a88be2447e9"),
         0x0E: (0x10040000, 8949760, "9b07381b9b181ed44fda7686328c1f5e04c51d3e2326174dfcde45f3281e48c5")}
BUFS = (0x10200000, 0x10200000 + SIZE)               # both below 0x11e00000


def say(*a):
    print("backup350:", *a, flush=True)


def image(d, base):
    """(version, problem) of a Garmin image"""
    w0, end, hwid, ver = struct.unpack_from("<4I", d)
    half = lambda p: struct.unpack_from("<H", d, p - base)[0] if 16 <= p - base <= len(d) - 2 else None
    if w0 != 0xEA000002 or half(end) != 0xA55A:
        return None, "no valid image"
    if half(hwid) != HWID:
        return None, f"HWID {half(hwid)}, expected {HWID}"
    return half(ver), None


def check(d):
    """True if both images are the ones of software 6.20"""
    if len(d) != SIZE:
        say(f"wrong size {len(d)}, expected {SIZE}")
        return False
    good = True
    for rgn, lo, hi in REGIONS:
        r = d[lo * BLK:(hi + 1) * BLK]
        if rgn not in STOCK:
            used = sum(any(x != 0xFF for x in r[i:i + 2048]) for i in range(0, len(r), 2048))
            say(f"region {rgn:02x}: blocks {lo:#04x}..{hi:#04x}, {used} of {len(r) // 2048} pages used")
            continue
        base, n, sha = STOCK[rgn]
        ver, bad = image(r, base)
        same = hashlib.sha256(r[:n]).hexdigest() == sha
        say(f"region {rgn:02x}: blocks {lo:#04x}..{hi:#04x},", bad or f"software {ver / 100:.2f},",
            "" if bad else "identical to Garmin's file" if same else "NOT the image in Garmin's 6.20 file")
        good &= same
    return good


class Unit(b2.Unit):
    MODEL, NAME, WIDTH = "nuvi 350", "nuvi350 ", 240


def read_unit(probe):
    prog = pathlib.Path(probe).read_bytes()
    if b"nandprobe (read-only)" not in prog:
        sys.exit(f"backup350: {probe} is not the read-only flash reader")
    u = Unit()
    u.load(b2.PROG, prog)
    t = time.monotonic()
    d = u.region(BUFS[0], 0, COUNT, None)
    say(f"read 1 of 2: {SIZE} bytes, sha256 {hashlib.sha256(d).hexdigest()}, {time.monotonic() - t:.0f} s")
    say("flash chip id:", u.nand_id)
    crc = u.region(BUFS[1], 0, COUNT, None, send=False)       # the flash again; the comparison needs no second transfer
    say(f"read 2 of 2: crc32 {crc:08x}, {time.monotonic() - t:.0f} s")
    if crc != zlib.crc32(d):
        sys.exit("backup350: the two reads differ. Nothing was saved, try again")
    say("both reads are identical")
    return d


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mode", choices=["read", "check"])
    ap.add_argument("file", type=pathlib.Path)
    ap.add_argument("--probe", default=b2.PROBE, help=argparse.SUPPRESS)
    a = ap.parse_args()
    if a.mode == "read":
        if os.path.lexists(a.file):
            sys.exit(f"backup350: {a.file} exists already, not overwritten")
        if not a.file.absolute().parent.is_dir():
            sys.exit(f"backup350: folder {a.file.absolute().parent} does not exist")
        d = read_unit(a.probe)
        with open(a.file, "xb") as f:
            f.write(d)
            f.flush()
            os.fsync(f.fileno())
        if a.file.read_bytes() != d:
            sys.exit(f"backup350: {a.file} reads back wrong, do not use it")
        say("saved", a.file)
    else:
        d = a.file.read_bytes()
    ok = check(d)
    say(f"sha256 {hashlib.sha256(d).hexdigest()}  {a.file}")
    if not ok:
        sys.exit("backup350: NOT the expected content, see above")
    say("OK")


if __name__ == "__main__":
    main()
