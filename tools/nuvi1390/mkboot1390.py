#!/usr/bin/env python3
"""mkboot1390 - build a region-0x0e image = m5 monitor + autoboot payload (NuttX). Offline only.

  tools/nuvi1390/mkboot1390.py baremetal/nuvi1390/monitor/m5.bin nuttx/nuttx.bin out.bin

Layout (RAM = image offset + 0x60000; the preboot loader copies [0x60000, end+2) and checks only 0xA55A at end):
  0x60000  m5.bin (header word 0x10 = b +4, 0x14 = "M5WR"; its own trailing 0xA55A stays as data)
  0x80000  payload header {"NXPL", len, crc32(zlib), load 0x01000000} + blob   (past m5's stacks 0x7e000-0x80000)
  end      0xA55A; header word [4] patched to point at it
"""
import struct, sys, zlib, hashlib
mon, pay, out = sys.argv[1:4]
m = bytearray(open(mon, 'rb').read())
p = open(pay, 'rb').read()
assert struct.unpack_from('<2I', m, 0x10) == (0xea000000, 0x5257354d), 'not an m5 image'
assert len(m) <= 0x1a000, 'monitor too big (save area 0x7a000)'
img = m + bytes(0x20000 - len(m))
img += struct.pack('<4I', 0x4c50584e, len(p), zlib.crc32(p) & 0xffffffff, 0x01000000) + p
img += bytes(len(img) & 1)
end = 0x60000 + len(img)
img += struct.pack('<H', 0xa55a)
struct.pack_into('<I', img, 4, end)
# the in-OS updater also needs the image to fit its 3 MB test area; sectors 0x4600.. (+4 MB) may hold the
# original firmware's copy (baremetal/nuvi1390/monitor/slot1390.h)
assert len(img) <= 3 * 1024 * 1024, 'too big: must stay below 3 MB'
open(out, 'wb').write(img)
print(f'{out}: {len(img)} bytes, payload {len(p)} B crc {zlib.crc32(p) & 0xffffffff:08x}, end {end:#x}, '
      f'sha256 {hashlib.sha256(img).hexdigest()}')
