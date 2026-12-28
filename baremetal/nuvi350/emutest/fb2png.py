#!/usr/bin/env python3
"""240x320-scan framebuffer dumps (.raw) -> upright 320x240 PNG next to them."""
import struct, sys, zlib
ch = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
for f in sys.argv[1:]:
    p = struct.unpack('<76800H', open(f, 'rb').read())
    rows = b''.join(b'\0' + b''.join(bytes(((v >> 11) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31))
           for v in (p[x * 240 + y] for x in range(320))) for y in range(240))
    open(f[:-4] + '.png', 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', 320, 240, 8, 2, 0, 0, 0))
        + ch(b'IDAT', zlib.compress(rows)) + ch(b'IEND', b''))
