#!/usr/bin/env python3
"""mkslot1390 - the 1390's "original firmware" slot image for the boot menu.  Offline only: never opens a USB device.

  mkslot1390.py build STOCK.bin OUT.slot            header sector + unmodified image (STOCK = blobs/nuvi1390/fw_02bd.bin)
  mkslot1390.py check X.slot                        validate a slot image
  mkslot1390.py ramtest X.slot OUT.bin [--start]    stub + slot for a RAM-only test: nuvimon.py run OUT.bin --addr 0x020ff000
                                                    default = check and report only; --start really starts the firmware
  mkslot1390.py slotwrite X.slot OUT.bin [--arm]    same with the slot writer; default = compare only.  --arm needs the
                                                    separately built slotwrite_armed.bin and the owner's go-ahead to WRITE
  mkslot1390.py check-layout LOADER.bin             recompute region 0x0e from the preboot loader's own region table

The outputs contain the vendor's firmware: keep them local (*.bin / *.slot are gitignored), never commit or upload them.
"""
import argparse, hashlib, os, re, struct, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
RAMPROG = os.path.join(HERE, "../../baremetal/nuvi1390/ramprog")
LAYOUT_H = os.path.join(HERE, "../../baremetal/nuvi1390/monitor/slot1390.h")
MAGIC, HWID, LOAD, HDR = 0x544C5347, 972, 0x60000, 512
STOCK_SHA256 = "9a8cb54768176201ca42f5a91ae223e646293217cf2f7c5df3651ca62438403f"      # 6.30, HWID 972
STUB_ADDR, STUB_SIZE = 0x020FF000, 0x1000
GO, ARM = 0x21214F47, 0x544F4C53


def layout():
    """sector constants from slot1390.h, so that there is one place to change them"""
    d = dict(re.findall(r"#define\s+(REGION_\w+|SLOT_FIRST|SLOT_END)\s+0x([0-9a-f]+)u", open(LAYOUT_H).read()))
    return {k: int(v, 16) for k, v in d.items()}


def slot_max():
    l = layout()
    return (l["SLOT_END"] - l["SLOT_FIRST"] - 1) * 512


def image_copy_len(img):
    """the preboot loader's checks; returns the bytes it copies"""
    if len(img) < 0x100 or len(img) % 4:
        raise ValueError("image size")
    if len(img) > slot_max():
        raise ValueError("image larger than the slot")
    entry, end, hwid, ver = struct.unpack_from("<4I", img)
    def half(p, what):
        o = p - LOAD
        if o < 16 or o % 2 or o + 2 > len(img):
            raise ValueError(f"{what} pointer outside the image")
        return struct.unpack_from("<H", img, o)[0]
    if entry != 0xEA000002 or half(end, "end") != 0xA55A or half(hwid, "HWID") != HWID or hwid >= end:
        raise ValueError("not a bootable HWID 972 image")
    half(ver, "version")
    return end - LOAD


def build(img, text="6.30"):
    copy = image_copy_len(img)
    h = struct.pack("<8I", MAGIC, 1, HWID, LOAD, len(img), zlib.crc32(img), copy, 0)
    h += hashlib.sha256(img).digest() + text.encode()[:31].ljust(32, b"\0")
    h = h.ljust(HDR - 4, b"\0")
    h += struct.pack("<I", zlib.crc32(h))
    return h + img + b"\xff" * (-len(img) % 512)


def check(slot):
    if len(slot) < HDR + 0x100:
        raise ValueError("too short")
    h = slot[:HDR]
    magic, fmt, hwid, load, n, crc, copy, flags = struct.unpack_from("<8I", h)
    if magic != MAGIC or fmt != 1 or flags or zlib.crc32(h[:-4]) != struct.unpack_from("<I", h, HDR - 4)[0]:
        raise ValueError("bad header")
    if hwid != HWID or load != LOAD:
        raise ValueError("for another device")
    img = slot[HDR:HDR + n]
    if len(img) != n or len(slot) != HDR + n + (-n % 512):
        raise ValueError("size does not match the header")
    if zlib.crc32(img) != crc or hashlib.sha256(img).digest() != h[32:64]:
        raise ValueError("image damaged (CRC/sha256)")
    if image_copy_len(img) != copy:
        raise ValueError("copy length does not match the image")
    return img


def with_stub(stub_file, slot, word):
    stub = open(stub_file, "rb").read()
    if len(stub) > STUB_SIZE - 4:
        raise ValueError(f"{stub_file}: stub too big")
    return stub.ljust(STUB_SIZE - 4, b"\0") + struct.pack("<I", word) + slot


def region_table(loader):
    """{id: (first sector, end sector)}: u8 id + u32 size in 4 KB units, packed from 0; starts with 0x2b, 0x05"""
    o = loader.find(struct.pack("<4I", 0x2B, 0x20, 0x05, 0x40))
    if o < 0:
        raise ValueError("region table not found")
    out, pos = {}, 0
    while True:
        rid, size = struct.unpack_from("<II", loader, o)
        out[rid & 0xFF] = (pos, pos + size * 8)
        if size == 0 or rid == 0x30:
            return out
        pos += size * 8; o += 8


def check_layout(loader):
    l, t = layout(), region_table(loader)
    if t[0x0E] != (l["REGION_FIRST"], l["REGION_END"]):
        raise ValueError(f"region 0x0e is {t[0x0E]}, slot1390.h says otherwise")
    if not l["REGION_FIRST"] < l["SLOT_FIRST"] < l["SLOT_END"] < l["REGION_END"]:
        raise ValueError("slot not inside region 0x0e")
    return t


def save(path, data):
    if not path.endswith((".bin", ".slot")):
        sys.exit("output must be named *.bin or *.slot (gitignored: it contains vendor firmware)")
    with open(path, "wb") as f:
        f.write(data)
    print(f"{path}: {len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("build"); p.add_argument("stock"); p.add_argument("out")
    p.add_argument("--any-version", action="store_true", help="accept an image other than the known 6.30 one")
    p = sp.add_parser("check"); p.add_argument("slot")
    p = sp.add_parser("ramtest"); p.add_argument("slot"); p.add_argument("out"); p.add_argument("--start", action="store_true")
    p = sp.add_parser("slotwrite"); p.add_argument("slot"); p.add_argument("out"); p.add_argument("--arm", action="store_true")
    p = sp.add_parser("check-layout"); p.add_argument("loader")
    a = ap.parse_args()
    rd = lambda f: open(f, "rb").read()
    try:
        if a.cmd == "build":
            img = rd(a.stock); sha = hashlib.sha256(img).hexdigest()
            if sha != STOCK_SHA256 and not a.any_version:
                sys.exit(f"not the known 6.30 image (sha256 {sha})")
            slot = build(img, "6.30" if sha == STOCK_SHA256 else "other"); check(slot); save(a.out, slot)
        elif a.cmd == "check":
            img = check(rd(a.slot)); f = layout()["SLOT_FIRST"]
            print(f"OK: {len(img)} bytes, crc32 {zlib.crc32(img):08x}, sha256 {hashlib.sha256(img).hexdigest()}, "
                  f"sectors {f:#x}..{f + (len(img) + 511) // 512:#x}")
        elif a.cmd == "ramtest":
            slot = rd(a.slot); check(slot)
            save(a.out, with_stub(os.path.join(RAMPROG, "stockram.bin"), slot, GO if a.start else 0))
            print("STARTS the original firmware (it writes its own settings and logs)" if a.start else "check only: starts nothing")
        elif a.cmd == "slotwrite":
            slot = rd(a.slot); check(slot)
            save(a.out, with_stub(os.path.join(RAMPROG, "slotwrite_armed.bin" if a.arm else "slotwrite.bin"), slot, ARM if a.arm else 0))
            print("ARMED: running this WRITES the slot to flash" if a.arm else "compare only: cannot write")
        else:
            for rid, (s, e) in check_layout(rd(a.loader)).items():
                print(f"region {rid:#04x}: sectors {s:#x}..{e:#x}")
            print("slot1390.h agrees")
    except (ValueError, OSError, struct.error) as e:
        sys.exit(f"FAILED: {e}")


if __name__ == "__main__":
    main()
