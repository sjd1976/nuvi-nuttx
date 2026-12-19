#!/usr/bin/env python3
"""Read a NuttX framebuffer snapshot back through the nuvi 52 USB monitor.

NuttX built with CONFIG_MT3351_FBSNAP_SEC=N copies the visible 480x272 RGB565
screen to 0x11100000 (16-byte header "FBSN", ticks, 272<<16|480, src) N seconds
after boot.  DRAM survives the watchdog reset, so once the monitor is back this
tool reads it (read-only 'D' commands, 4 KiB each) and writes a PNG.

usage: fbsnap.py OUT.png [--raw ADDR]   (--raw: headerless 480x272 RGB565 at ADDR,
                                       e.g. LVGL's off-screen buffer from its log)
"""
import os, struct, sys, time

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))  # tools/
import nuvimon                                              # noqa: E402
from PIL import Image                                       # noqa: E402

BASE = 0x11100000
W, H = 480, 272


def read(m, addr, length):
    s = m.cmd("D", 4, addr, length)
    data = b""
    for p in m.replies(s, b"d", timeout=5.0):
        if p is None:
            if len(data) >= length:
                break
            continue
        if p[1] != 0:
            sys.exit(f"fbsnap: monitor error {p[1]} at {addr:#x}")
        data += p[8:]
        if len(data) >= length:
            break
    if len(data) < length:
        sys.exit(f"fbsnap: short read at {addr:#x} ({len(data)}/{length})")
    return data[:length]


def main():
    if len(sys.argv) == 4 and sys.argv[2] == "--raw":
        data_at = int(sys.argv[3], 0); ticks = src = 0
        m = nuvimon.Mon()
    elif len(sys.argv) == 2:
        m = nuvimon.Mon()
        hdr = read(m, BASE, 16)
        magic, ticks, dims, src = struct.unpack("<4I", hdr)
        if magic != 0x4E534246:
            sys.exit(f"fbsnap: no snapshot at {BASE:#x} (magic {magic:#010x})")
        if dims != (H << 16) | W:
            sys.exit(f"fbsnap: unexpected dims {dims:#x}")
        data_at = BASE + 16
    else:
        sys.exit(__doc__)
    t0 = time.monotonic()
    raw = b""
    n = W * H * 2
    while len(raw) < n:
        k = min(4096, n - len(raw))
        raw += read(m, data_at + len(raw), k)
    img = Image.new("RGB", (W, H))
    px = img.load()
    for i in range(W * H):
        v = raw[2 * i] | (raw[2 * i + 1] << 8)
        r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
        px[i % W, i // W] = ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))
    img.save(sys.argv[1])
    print(f"fbsnap: {sys.argv[1]} (taken at tick {ticks}, fb {src:#x}, read in {time.monotonic() - t0:.1f} s)")


if __name__ == "__main__":
    main()
