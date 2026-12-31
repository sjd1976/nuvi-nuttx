#!/usr/bin/env python3
"""mkslot52 - the 52's "original firmware" slot image for the boot menu.  Offline only: never opens a USB device.

  mkslot52.py build STOCK.bin OUT.slot            header sector + unmodified image (STOCK = fw_all.bin of 4.00)
  mkslot52.py check X.slot                        validate a slot image
  mkslot52.py slotwrite X.slot OUT.bin [--arm]    slot writer + slot: nuvimon.py run OUT.bin (from the monitor).
                                                  Default = compare only.  --arm needs the separately built
                                                  slotwrite_armed.bin and the owner's go-ahead to WRITE

Same slot format as the 1390 (tools/nuvi1390/mkslot1390.py, whose code this uses).  The outputs contain the vendor's
firmware: keep them local (*.bin / *.slot are gitignored), never commit or upload them.
"""
import argparse, hashlib, os, struct, sys, zlib
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "../nuvi1390"))
import mkslot1390 as mk

mk.HWID, mk.LOAD, mk.STUB_SIZE = 1613, 0x10032000, 0x2000
mk.LAYOUT_H = os.path.join(HERE, "../../baremetal/nuvi52/monitor/slot52.h")
STOCK_SHA256 = "c48855628d3fc7264c2840064eeee0ef7844bb09112bbf8e77dfb3c3aae24c6b"      # 4.00, HWID 1613
RAMPROG = os.path.join(HERE, "../../baremetal/nuvi52/ramprog")


def image_copy_len(img):
    """the preboot loader's checks; returns the bytes it copies"""
    if len(img) < 0x100 or len(img) % 4 or len(img) > mk.slot_max():
        raise ValueError("image size")
    _, mark, hwid, _, n = struct.unpack_from("<5I", img)
    if n % 4 or n > len(img) - 4 or img[n:n + 4] != b"LEND":
        raise ValueError("no LEND marker")
    if img[mark - mk.LOAD:][:2] != b"\x5a\xa5" or img[hwid - mk.LOAD:][:2] != struct.pack("<H", mk.HWID):
        raise ValueError("not a bootable HWID 1613 image")
    return n


mk.image_copy_len = image_copy_len


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("build"); p.add_argument("stock"); p.add_argument("out")
    p = sp.add_parser("check"); p.add_argument("slot")
    p = sp.add_parser("slotwrite"); p.add_argument("slot"); p.add_argument("out"); p.add_argument("--arm", action="store_true")
    a = ap.parse_args()
    rd = lambda f: open(f, "rb").read()
    try:
        if a.cmd == "build":
            img = rd(a.stock)
            if hashlib.sha256(img).hexdigest() != STOCK_SHA256:
                sys.exit("not the known 4.00 image (the monitor accepts no other)")
            slot = mk.build(img, "4.00"); mk.check(slot); mk.save(a.out, slot)
        elif a.cmd == "check":
            img = mk.check(rd(a.slot)); f = mk.layout()["SLOT_FIRST"]
            print(f"OK: {len(img)} bytes, crc32 {zlib.crc32(img):08x}, sha256 {hashlib.sha256(img).hexdigest()}, "
                  f"sectors {f}..{f + (len(img) + 511) // 512}")
        else:
            slot = rd(a.slot); mk.check(slot)
            mk.save(a.out, mk.with_stub(os.path.join(RAMPROG, "slotwrite_armed.bin" if a.arm else "slotwrite.bin"), slot, mk.ARM if a.arm else 0))
            print("ARMED: running this WRITES the slot to flash" if a.arm else "compare only: cannot write")
    except (ValueError, OSError, struct.error) as e:
        sys.exit(f"FAILED: {e}")


if __name__ == "__main__":
    main()
