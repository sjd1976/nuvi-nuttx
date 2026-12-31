#!/usr/bin/env python3
"""Slot A and slot B files for the menu emulation: tiny programs that only end with exit code 42 (NuttX) or 43 (Garmin),
followed by random bytes.  mkslots.py SLOT_A SLOT_B"""
import random, struct, sys, zlib
import lz4.block

BASE = 0x10040000
rnd = random.Random(1)
stop = lambda code: struct.pack("<3I", 0xE3A00000 | code, 0xE3A070F8, 0xEF000000)      # mov r0,code; mov r7,248; svc 0


def slot(magic, addr, raw):
    comp = lz4.block.compress(raw, mode="high_compression", compression=9, store_size=False)
    return struct.pack("<8sIIIIIII28s", magic, 1, 1, addr, len(raw), zlib.crc32(raw), len(comp), zlib.crc32(comp), b"test") + comp


nuttx = stop(42) + rnd.randbytes(150000)
n = 0x10 + 12 + 100000
garmin = struct.pack("<4I", 0xEA000002, BASE + n + 4, BASE + n, BASE + n + 2) + stop(43) + rnd.randbytes(100000) + struct.pack("<3H", 660, 360, 0xA55A)
garmin += rnd.randbytes(50000)
open(sys.argv[1], "wb").write(slot(b"NV20NUTX", 0x10100000, nuttx))
open(sys.argv[2], "wb").write(slot(b"NV20GARM", BASE, garmin))
