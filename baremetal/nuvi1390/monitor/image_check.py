#!/usr/bin/env python3
"""Offline image check for the HWID 972 format. Never opens a USB device."""
import hashlib
import pathlib
import struct
import sys

def inspect(path):
    data = pathlib.Path(path).read_bytes()
    if len(data) < 18 or len(data) % 2:
        raise ValueError('image must have an even length and a complete header')
    branch, end, hwid_ptr, version_ptr = struct.unpack_from('<4I', data)
    base = 0x60000
    if branch & 0xff000000 != 0xea000000:
        raise ValueError('entry must be an ARM unconditional branch')
    def halfword(ptr):
        off = ptr - base
        if off < 16 or off % 2 or off + 2 > len(data):
            raise ValueError('header pointer is outside the image')
        return struct.unpack_from('<H', data, off)[0]
    if halfword(end) != 0xa55a:
        raise ValueError('missing 0xA55A end marker')
    if not base + 16 <= end <= base + len(data) - 2:
        raise ValueError('invalid copied image length')
    if hwid_ptr + 2 > end or version_ptr + 2 > end:
        raise ValueError('identity must lie inside the copied image')
    if halfword(hwid_ptr) != 972:
        raise ValueError('wrong hardware ID; expected 972')
    print(f'{path}: {len(data)} bytes; copy length {end-base:#x}; '
          f'HWID 972; version {halfword(version_ptr)}; '
          f'SHA256 {hashlib.sha256(data).hexdigest()}')
    print('Offline structural checks only. NOT proof of hardware compatibility.')

if __name__ == '__main__':
    inspect(sys.argv[1])
