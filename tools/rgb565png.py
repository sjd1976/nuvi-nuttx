#!/usr/bin/env python3
"""Convert 480x272 little-endian RGB565 dumps (boot-screen previews) to PNG: rgb565png.py FILE.rgb565 [...]"""
import sys
from PIL import Image
W, H = 480, 272
for path in sys.argv[1:]:
    raw = open(path, 'rb').read()
    img = Image.new('RGB', (W, H))
    px = img.load()
    for i in range(W * H):
        v = raw[2 * i] | raw[2 * i + 1] << 8
        r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
        px[i % W, i // W] = (r * 255 // 31, g * 255 // 63, b * 255 // 31)
    out = path[:-len('.rgb565')] + '.png' if path.endswith('.rgb565') else path + '.png'
    img.save(out)
    print(out)
