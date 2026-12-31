#!/usr/bin/env python3
"""Try a dual-boot image of the nuvi 350 without writing its flash.

  ramtest350.py BUNDLE.bin              offline: check the image and say what would be loaded
  ramtest350.py BUNDLE.bin --run        load it into RAM and start its menu

BUNDLE.bin comes from mkboot350.py.  Its two slots go to RAM, and a test build of the start menu (ram350.bin: the same
source, reading the slots from RAM) runs as after power-on.  The unit must be in a USB monitor.  One start per upload:
NuttX and Garmin use the RAM of the slots.  RESET brings back what is installed.  Build first:
  make -C baremetal/nuvi350/monitor ram350.bin && make -C baremetal/nuvi350/ramprog ramtest350.bin"""
import argparse
import pathlib
import struct
import sys
import zlib

import nuvupdate200 as n

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
SLOTS = ((0x020000, b"NV35NUTX", 0x11A00000, 0x1E0000), (0x300000, b"NV35GARM", 0x11400000, 0x600000))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("bundle")
    ap.add_argument("--run", action="store_true")
    a = ap.parse_args()
    d = pathlib.Path(a.bundle).read_bytes()
    prog = (ROOT / "baremetal/nuvi350/ramprog/ramtest350.bin").read_bytes()
    slots = []
    for off, magic, addr, room in SLOTS:
        clen, ccrc = struct.unpack_from("<II", d, off + 28)
        s = d[off:off + 64 + clen]
        if d[off:off + 8] != magic or len(s) != 64 + clen or len(s) > room or zlib.crc32(s[64:]) != ccrc:
            sys.exit(f"{magic.decode()}: not a good slot at {off:#x}")
        print(f"{magic.decode()}: {len(s)} bytes -> {addr:#x}")
        slots.append((addr, s))
    if not a.run:
        return
    n.UNIT = "350"
    dev = n.Dev()
    mode, ver = dev.probe_mode()
    if mode != "mon" or not ver.startswith("nuvi350"):
        dev.close()
        sys.exit(f"not in a nuvi 350 monitor: {mode} {ver!r}")
    print("monitor:", ver)
    for addr, s in slots:
        dev.load(addr, s)
    dev.load(n.NUTTX_LOAD, prog)
    dev.exec_at(n.NUTTX_LOAD)
    dev.close()
    print("started: the menu must be on the screen")


if __name__ == "__main__":
    main()
