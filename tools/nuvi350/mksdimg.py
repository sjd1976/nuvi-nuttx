#!/usr/bin/env python3
"""Wrap nuttx.bin for the SD loader (baremetal/nuvi350/monitor/sdboot.h) of the nuvi 350 or 200.
The build says which unit it is for; the file must be called NUTTX.IMG (350) or NUVI200.IMG (200).
usage: mksdimg.py nuttx.bin FOLDER|FILE.IMG [version text]"""
import pathlib, re, struct, sys, zlib
if len(sys.argv) < 3: sys.exit(__doc__)
d = pathlib.Path(sys.argv[1]).read_bytes()
if d[3] >> 4 != 0xe or not 100000 < len(d) < 0x1d00000: sys.exit("this does not look like nuttx.bin")
boards = set(re.findall(rb"NUVI-BOARD:(\d+);", d))
if boards not in ({b"350"}, {b"200"}): sys.exit(f"cannot tell the unit this build is for: {sorted(boards)}")
board = boards.pop().decode()
magic, name = {"350": (b"NV530IMG", "NUTTX.IMG"), "200": (b"NV200IMG", "NUVI200.IMG")}[board]
out = pathlib.Path(sys.argv[2])
if out.is_dir(): out /= name
if out.name.upper() != name: sys.exit(f"a build for the nuvi {board} must be called {name}")
v = " ".join(sys.argv[3:]).encode("ascii")[:34]
h = struct.pack("<8sIII44s", magic, len(d), zlib.crc32(d), 0x10100000, v)
out.write_bytes(h.ljust(512, b"\0") + d)
print(f"{out}: nuvi {board}, {len(d)} bytes, crc {zlib.crc32(d):08x}, {v.decode()}")
