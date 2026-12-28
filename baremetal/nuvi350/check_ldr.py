#!/usr/bin/env python3
"""Offline header check for nuvi 350 (HWID 476, or the number given) SD loader images. Touches no device."""
import hashlib, pathlib, struct, sys

BASE = 0x10040000
HWID = int(sys.argv[2]) if len(sys.argv) > 2 else 476

def main(path):
    d = pathlib.Path(path).read_bytes()
    branch, end, hwid, ver = struct.unpack_from('<4I', d)
    def half(p):
        o = p - BASE
        if o < 16 or o % 2 or o + 2 > len(d):
            sys.exit(f'{path}: header pointer {p:#x} outside the image')
        return struct.unpack_from('<H', d, o)[0]
    if branch >> 24 != 0xea: sys.exit('entry is not an ARM branch')
    if half(end) != 0xa55a: sys.exit('no 0xA55A end marker')
    if max(hwid, ver) >= end: sys.exit('identity is outside the copied part')
    if half(hwid) != HWID: sys.exit(f'wrong HWID {half(hwid)}, expected {HWID}')
    print(f'{path}: {len(d)} bytes, HWID {HWID}, version {half(ver)}, sha256 {hashlib.sha256(d).hexdigest()}')

main(sys.argv[1])
