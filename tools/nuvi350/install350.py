#!/usr/bin/env python3
"""Install an image into the main software area (region 0x0e) of a nuvi 350, or put Garmin's back.

  install350.py IMAGE.bin                                   checks the file, no unit needed
  install350.py IMAGE.bin --check                           loads it into RAM; the unit checks everything, writes nothing
  install350.py IMAGE.bin --expect-sha256 SHA --confirm "write region 0x0e"          writes the flash

IMAGE.bin comes from mkboot350.py, or is Garmin's own 6.20 main software.  The unit must show our start menu or USB
monitor.  If it cannot (region 0x0e damaged): ramload350.py starts one from Garmin's factory loader.
Back up first (backup350.py).  Everything in the area is erased, also /mnt/cfg.  Do not unplug while it writes; if it is
interrupted, use ramload350.py and install again.  Afterwards press RESET."""
import argparse
import hashlib
import pathlib
import struct
import sys
import zlib

import nuvupdate200 as n
import spare350

BLOCKS, PPB, PAGE = 78, 64, 2048
FIRST_ROW = 0x1B * PPB
BASE, CMD, DATA, PROG = 0x10040000, 0x101FF000, 0x10200000, 0x10100000
MAGIC, CHECK, WRITE = 0x35334E49, 1, 0x57523045
PROGRAM = pathlib.Path(__file__).resolve().parents[2] / "baremetal/nuvi350/ramprog/install350.bin"


def check_image(d):
    if len(d) < 64 or len(d) > BLOCKS * PPB * PAGE:
        sys.exit(f"install350: bad size {len(d)}")
    w0, *ptr = struct.unpack_from("<4I", d)
    half = [struct.unpack_from("<H", d, p - BASE)[0] if 16 <= p - BASE <= len(d) - 2 else None for p in ptr]
    if w0 != 0xEA000002 or half != [0xA55A, 476, 620]:
        sys.exit("install350: not an image for the nuvi 350 (HWID 476, 6.20)")


def records(d):
    """Page number, data and spare bytes of every page that is not empty."""
    d += b"\xff" * (-len(d) % PAGE)
    out = bytearray()
    for p in range(len(d) // PAGE):
        page = d[p * PAGE:(p + 1) * PAGE]
        if page != b"\xff" * PAGE:
            out += struct.pack("<I", p) + page + spare350.spare(FIRST_ROW + p, page)
    return bytes(out), len(out) // (4 + PAGE + 64)


def command(rec, count, write):
    return struct.pack("<4I", MAGIC, WRITE if write else CHECK, count, zlib.crc32(rec))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--expect-sha256")
    ap.add_argument("--confirm")
    a = ap.parse_args()
    d = pathlib.Path(a.image).read_bytes()
    sha = hashlib.sha256(d).hexdigest()
    check_image(d)
    if a.expect_sha256 and a.expect_sha256 != sha:
        sys.exit(f"install350: sha256 is {sha}, not the expected one")
    write = a.confirm is not None
    if write and (a.confirm != "write region 0x0e" or not a.expect_sha256 or a.check):
        sys.exit('install350: writing needs --expect-sha256 and --confirm "write region 0x0e", without --check')
    rec, count = records(d)
    print(f"{a.image}: {len(d)} bytes, {count} pages, sha256 {sha}: OK", flush=True)
    if not (write or a.check):
        return
    n.UNIT = "350"
    dev = n.Dev()
    mode, ver = dev.probe_mode()
    if mode != "mon" or not ver.startswith("nuvi350"):
        dev.close()
        sys.exit(f"install350: not in a nuvi 350 monitor: {mode} {ver!r}")
    print("monitor:", ver, flush=True)
    dev.load(DATA, rec)
    dev.load(PROG, PROGRAM.read_bytes())
    dev.load(CMD, command(rec, count, write))
    dev.exec_at(PROG)
    out, seen = "", 0
    for _ in range(180):                      # up to 3 minutes
        t = dev.nsh_wait(1.0)
        out += t
        if t:
            print(t, end="", flush=True)
        if "INSTALLED" in out or "check OK" in out and out.endswith("\n") or "FAILED" in out and out.endswith("\n"):
            break
    dev.close()
    if ("INSTALLED" if write else "check OK") not in out:
        sys.exit("install350: NOT successful." + (" The area may be incomplete: do not press RESET, run it again" if write else ""))
    print("done." + (" Press RESET." if write else " Nothing was written."))


if __name__ == "__main__":
    main()
