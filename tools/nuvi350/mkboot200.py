#!/usr/bin/env python3
"""Bundle dual200.bin + LZ4-HC NuttX + LZ4-HC stock Garmin 3.60 into a single
region-0x0e dual-boot image for the Garmin nuvi 200 (HWID 660, sw 3.60).

Layout inside region 0x0e (55 NAND blocks = 7,208,960 B = 6.875 MiB, phys 0x17..0x4d):
  0x000000 (phys 0x17, 1 blk):       dual200.bin (Garmin 0x0e header -> 0xA55A, HWID 660, VER 360)
  0x020000 (phys 0x18..0x2e, 23 blk): Slot A - 64-byte NV20NUTX hdr + LZ4-HC nuttx.bin
  0x300000 (phys 0x2f..0x4d, 31 blk): Slot B - 64-byte NV20GARM hdr + LZ4-HC rgn_0e_stock_360.bin

Offline only; touches no device.
"""
import argparse
import hashlib
import pathlib
import re
import struct
import sys
import zlib

import lz4.block

IMAGE_BASE = 0x10040000
HWID = 660
VER = 360
MAX_MON_LEN = 0x20000
SLOT_A_OFF = 0x020000
SLOT_A_MAX_LEN = 15 * 0x20000  # phys 0x18..0x26 (0x27..0x2e reserved for /mnt/cfg)
SLOT_B_OFF = 0x300000
MAX_REGION_0E_LEN = 0x6E0 * 4096  # 7,208,960 B (55 * 128 KB)
RGN_BLK = 0x17                 # physical block of region 0x0e
UNIT, MON, STOCK = "200", "dual200.bin", "Garmin 3.60 (HWID 660)"
MAGIC_OS, MAGIC_STOCK = b"NV20NUTX", b"NV20GARM"
HDR_FMT = "<8sIIIIIII28s"
HDR_SIZE = struct.calcsize(HDR_FMT)
assert HDR_SIZE == 64


def check_garmin_hdr(data, name):
    if len(data) < 16 or len(data) % 2:
        sys.exit(f"{name}: bad length {len(data)}")
    w0, p_end, p_hwid, p_ver = struct.unpack_from("<4I", data, 0)
    if w0 != 0xEA000002:
        sys.exit(f"{name}: entry word {w0:#010x} != 0xea000002")

    def half(ptr, label):
        off = ptr - IMAGE_BASE
        if off < 16 or off % 2 or off + 2 > len(data):
            sys.exit(f"{name}: {label} pointer {ptr:#x} outside image")
        return struct.unpack_from("<H", data, off)[0]

    if half(p_end, "0xa55a") != 0xA55A:
        sys.exit(f"{name}: missing 0xa55a marker at {p_end:#x}")
    if max(p_hwid, p_ver) >= p_end:
        sys.exit(f"{name}: identity halfwords outside copied prefix")
    if half(p_hwid, "HWID") != HWID:
        sys.exit(f"{name}: wrong HWID {half(p_hwid, 'HWID')}, expected {HWID}")
    if half(p_ver, "VER") != VER:
        sys.exit(f"{name}: wrong VER {half(p_ver, 'VER')}, expected {VER}")


def build_slot(magic, load_addr, raw, label):
    comp = lz4.block.compress(raw, mode="high_compression", compression=9, store_size=False)
    check = lz4.block.decompress(comp, uncompressed_size=len(raw))
    if check != raw:
        sys.exit(f"{magic.decode()}: LZ4 round-trip mismatch")
    raw_crc = zlib.crc32(raw) & 0xFFFFFFFF
    comp_crc = zlib.crc32(comp) & 0xFFFFFFFF
    lbl = label.encode("ascii", "replace")[:28]
    hdr = struct.pack(
        HDR_FMT, magic, 1, 1, load_addr, len(raw), raw_crc, len(comp), comp_crc, lbl
    )
    return hdr + comp, raw_crc, len(comp), comp_crc


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("monitor", help=MON)
    ap.add_argument("nuttx", help=f"nuvi{UNIT}:home nuttx.bin")
    ap.add_argument("stock", help=f"stock region 0x0e: {STOCK}")
    ap.add_argument("out", help="output region-0x0e image path")
    ap.add_argument("--label", default=f"NuttX nuvi{UNIT}:home", help="Slot A label (<=28 ASCII chars)")
    a = ap.parse_args()

    mon = pathlib.Path(a.monitor).read_bytes()
    nuttx = pathlib.Path(a.nuttx).read_bytes()
    stock = pathlib.Path(a.stock).read_bytes()

    if len(mon) > MAX_MON_LEN:
        sys.exit(f"monitor too large: {len(mon)} > {MAX_MON_LEN}")
    check_garmin_hdr(mon, "monitor")

    if len(nuttx) < 100000 or (nuttx[3] >> 4) != 0xE:
        sys.exit("nuttx image does not look like a valid ARM nuttx.bin")
    boards = set(re.findall(rb"NUVI-BOARD:(\d+);", nuttx))
    if boards != {UNIT.encode()}:
        sys.exit(f"nuttx image board marker is {sorted(boards)}, expected {UNIT}")

    check_garmin_hdr(stock, "stock software")

    slot_a, a_rcrc, a_clen, a_ccrc = build_slot(MAGIC_OS, 0x10100000, nuttx, a.label)
    slot_b, b_rcrc, b_clen, b_ccrc = build_slot(MAGIC_STOCK, 0x10040000, stock, STOCK)

    if len(slot_a) > SLOT_A_MAX_LEN:
        sys.exit(
            f"Slot A too large: {len(slot_a)} B (max {SLOT_A_MAX_LEN} B; "
            "the next 1 MB is /mnt/cfg)"
        )
    if SLOT_A_OFF + len(slot_a) > SLOT_B_OFF:
        sys.exit(
            f"Slot A too large: {len(slot_a)} B (max {SLOT_B_OFF - SLOT_A_OFF} B)"
        )
    if SLOT_B_OFF + len(slot_b) > MAX_REGION_0E_LEN:
        sys.exit(
            f"Slot B too large: {SLOT_B_OFF + len(slot_b)} B (max {MAX_REGION_0E_LEN} B)"
        )

    out = bytearray(b"\xff" * (SLOT_B_OFF + len(slot_b)))
    out[:len(mon)] = mon
    out[SLOT_A_OFF:SLOT_A_OFF + len(slot_a)] = slot_a
    out[SLOT_B_OFF:SLOT_B_OFF + len(slot_b)] = slot_b
    if len(out) % 2:
        out.append(0xFF)

    # Re-verify outer Garmin header on final bundled image
    check_garmin_hdr(bytes(out), "dual-boot bundle")

    out_path = pathlib.Path(a.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)
    sha = hashlib.sha256(out).hexdigest()

    def blks(off, length):
        b0 = RGN_BLK + off // 0x20000
        b1 = RGN_BLK + (off + length - 1) // 0x20000
        return f"phys 0x{b0:02x}..0x{b1:02x} ({b1 - b0 + 1} blks)"

    print(f"monitor : {len(mon):>7} B @ 0x000000  {blks(0, len(mon))}")
    print(f"Slot A  : {len(slot_a):>7} B @ 0x{SLOT_A_OFF:06x}  {blks(SLOT_A_OFF, len(slot_a))}  "
          f"(raw {len(nuttx)} crc {a_rcrc:08x}, comp {a_clen} crc {a_ccrc:08x})")
    print(f"Slot B  : {len(slot_b):>7} B @ 0x{SLOT_B_OFF:06x}  {blks(SLOT_B_OFF, len(slot_b))}  "
          f"(raw {len(stock)} crc {b_rcrc:08x}, comp {b_clen} crc {b_ccrc:08x})")
    spare = MAX_REGION_0E_LEN - len(out)
    print(f"total   : {len(out):>7} B / {MAX_REGION_0E_LEN} B (spare {spare} B = {spare // 0x20000} full blks)")
    print(f"output  : {out_path}")
    print(f"sha256  : {sha}")
    return out_path


if __name__ == "__main__":
    main()
