#!/usr/bin/env python3
"""Decode the last 'snap' screenshot in a NuttX console log to a PNG.
   nuvisnap.py LOG OUT.png   (format: apps/examples/nuvitools/snap_main.c;
   one RLE+base64 line per row, a lost/damaged row is left black)"""
import base64, re, sys
from PIL import Image

def decode(log):
    txt = open(log, errors='replace').read()
    m = list(re.finditer(r'SNAP (\d+) (\d+)\n(.*?)SNAPEND', txt, re.S))
    if not m:
        sys.exit('no SNAP block in ' + log)
    m = m[-1]
    w, h = int(m.group(1)), int(m.group(2))
    rows = {}
    for l in m.group(3).splitlines():
        lm = re.fullmatch(r'(\d+):([A-Za-z0-9+/=]+)', l.strip())
        if not lm:
            continue
        try:
            d = base64.b64decode(lm.group(2))
        except Exception:
            continue
        px, i = [], 0
        try:
            while i < len(d) and len(px) < w:
                c = d[i]; i += 1
                if c & 0x80:
                    px += [d[i] | d[i + 1] << 8] * (c & 0x7f); i += 2
                else:
                    for _ in range(c):
                        px.append(d[i] | d[i + 1] << 8); i += 2
        except IndexError:
            continue
        if len(px) == w:
            rows[int(lm.group(1))] = px
    if len(rows) < h:
        print('warning: %d of %d rows (missing rows black)' % (len(rows), h))
    im = Image.new('RGB', (w, h))
    im.putdata([((p >> 11) << 3, ((p >> 5) & 63) << 2, (p & 31) << 3)
                for y in range(h) for p in rows.get(y, [0] * w)])
    return im

if __name__ == '__main__':
    decode(sys.argv[1]).save(sys.argv[2])
    print('nuvisnap: wrote', sys.argv[2])
