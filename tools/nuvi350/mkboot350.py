#!/usr/bin/env python3
"""Bundle dual350.bin + NuttX + stock Garmin 6.20 into one region-0x0e image for the Garmin nuvi 350 (HWID 476).

  mkboot350.py dual350.bin nuttx.bin STOCK_0e_620.bin OUT.bin [--label TEXT]

The common code is in mkboot200.py.  Region 0x0e = 78 blocks of 128 KB, phys 0x1b..0x68:
  0x000000 (0x1b):       dual350.bin
  0x020000 (0x1c..0x2a): slot A, NV35NUTX
  0x200000 (0x2b..0x32): left empty, /mnt/cfg
  0x300000 (0x33..0x4e): slot B, NV35GARM
  0x680000 (0x4f..0x63): Garmin's label texts, not compressed: Garmin reads them from the flash while it runs.  One
                         number in the slot B copy is changed to point here; it depends on the size of dual350.bin.
Offline only; touches no device."""
import hashlib
import pathlib
import struct
import sys

import mkboot200 as m

TEXT_OFF = 0x680000
TEXT_PTR = 0x10885C            # place in the 6.20 image: what is added to the end-mark address to get the text's offset
TEXT_VAL = (4 - m.IMAGE_BASE) & 0xFFFFFFFF
STOCK_SHA = "9b07381b9b181ed44fda7686328c1f5e04c51d3e2326174dfcde45f3281e48c5"

m.__doc__ = __doc__
m.HWID, m.VER, m.RGN_BLK = 476, 620, 0x1B
m.MAX_REGION_0E_LEN = TEXT_OFF
m.UNIT, m.MON, m.STOCK = "350", "dual350.bin", "Garmin 6.20 (HWID 476)"
m.MAGIC_OS, m.MAGIC_STOCK = b"NV35NUTX", b"NV35GARM"


def end_mark(image):
    return struct.unpack_from("<I", image, 4)[0] - m.IMAGE_BASE


def point_to_text(stock, monitor):
    """Garmin's copy with the text address changed, and the texts (from the end mark on)."""
    if hashlib.sha256(stock).hexdigest() != STOCK_SHA:
        sys.exit("stock software: not the known Garmin 6.20 for the nuvi 350")
    if struct.unpack_from("<I", stock, TEXT_PTR)[0] != TEXT_VAL:
        sys.exit("stock software: text pointer not found")
    out = bytearray(stock)
    struct.pack_into("<I", out, TEXT_PTR, (TEXT_VAL + TEXT_OFF - end_mark(monitor)) & 0xFFFFFFFF)
    return bytes(out), stock[end_mark(stock):]


def main():
    build, state = m.build_slot, {}

    def build_slot(magic, load_addr, raw, label):
        if magic == m.MAGIC_STOCK:
            raw, state["text"] = point_to_text(raw, state["mon"])
        return build(magic, load_addr, raw, label)

    check = m.check_garmin_hdr

    def check_hdr(data, name):
        check(data, name)
        if name == "monitor":
            state["mon"] = data

    m.build_slot, m.check_garmin_hdr = build_slot, check_hdr
    out = m.main()
    d = out.read_bytes().ljust(TEXT_OFF, b"\xff") + state["text"]
    if len(d) > 78 * 0x20000:
        sys.exit("too large")
    out.write_bytes(d)
    print(f"texts   : {len(state['text'])} B @ {TEXT_OFF:#x}\nfinal   : {len(d)} B\nsha256  : {hashlib.sha256(d).hexdigest()}  (this one counts)")


if __name__ == "__main__":
    main()
