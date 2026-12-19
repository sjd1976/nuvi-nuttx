#!/usr/bin/env python3
"""Make and inspect self-update packages (.nvu) for nuvi 52 (HWID 1613) and nuvi 1390 (HWID 972).

Format (little-endian, struct nvu_header_s):
  0  'NUVIUPD1'   8  u32 header_size=64   12 u32 hwid   16 u32 payload_size   20 u32 payload_crc32
  24 version[32] (NUL-padded)   56 u32 flags=0   60 u32 header_crc32 (bytes 0..59)
followed by the region 0x0e image. CRC32 = zlib.

Usage:
  mkupdate.py --device 52   IMAGE VERSION [-o nuvi52_update.nvu]
  mkupdate.py --device 1390 IMAGE VERSION [-o nuvi1390_update.nvu]
  mkupdate.py --info FILE.nvu
  mkupdate.py --test-corrupt FILE.nvu OUTDIR
"""
import argparse
import os
import struct
import sys
import zlib

MAGIC = b"NUVIUPD1"
HDR = struct.Struct("<8sIIII32sI")

PROFILES = {
    "52": {"hwid": 1613, "base": 0x10032000, "default_out": "nuvi52_update.nvu", "wrong_hwid": 1712},
    "1390": {"hwid": 972, "base": 0x60000, "default_out": "nuvi1390_update.nvu", "wrong_hwid": 1613,
             "hwid_half": 0x03CC, "ver_half": 0x0276, "max_image": 0x400000 - 64},
}
HWID_TO_DEV = {p["hwid"]: k for k, p in PROFILES.items()}


def boot_check(img, device="1390"):
    u32 = lambda o: struct.unpack_from("<I", img, o)[0]
    u16 = lambda o: struct.unpack_from("<H", img, o)[0]
    if len(img) % 2:
        return "odd length"
    if len(img) < 0x100:
        return "too short"
    p = PROFILES[device]
    base = p["base"]
    if device == "52":
        p4 = u32(4) - base
        if not (0 <= p4 < len(img) - 1) or u16(p4) != 0xA55A:
            return "magic 0xa55a missing"
        L = u32(0x10)
        if not (0 < L <= len(img) - 4) or u32(L) != 0x444E454C:
            return "'LEND' missing"
        p8 = u32(8) - base
        if not (0 <= p8 < L) or u16(p8) != 0x064D:
            return "HWID 0x064d missing"
        return None
    if len(img) > p["max_image"]:
        return f"too big ({len(img)} > {p['max_image']})"
    if u32(0) != 0xEA000002:
        return f"word[0] {u32(0):#010x} != 0xea000002"
    def ptr(o):
        a = u32(o) - base
        return a if 0 <= a <= len(img) - 2 else None
    pa, ph, pv = ptr(4), ptr(8), ptr(12)
    if pa is None or u16(pa) != 0xA55A:
        return "0xa55a marker missing"
    if ph is None or u16(ph) != p["hwid_half"]:
        return "HWID 0x03cc missing"
    if pv is None or u16(pv) != p["ver_half"]:
        return "version 0x0276 missing"
    return None


def make(img, version, hwid):
    v = version.encode()[:31]
    head = HDR.pack(MAGIC, 64, hwid, len(img), zlib.crc32(img), v.ljust(32, b"\0"), 0)
    return head + struct.pack("<I", zlib.crc32(head)) + img


def info(data, expect_device=None):
    if len(data) < 64:
        return "too short"
    magic, hs, hwid, plen, pcrc, ver, flags = HDR.unpack_from(data)
    hcrc = struct.unpack_from("<I", data, 60)[0]
    dev = HWID_TO_DEV.get(hwid)
    hwid_ok = dev is not None and (expect_device is None or dev == expect_device)
    ok = (magic == MAGIC and hs == 64 and hcrc == zlib.crc32(data[:60]) and hwid_ok
          and plen == len(data) - 64 and pcrc == zlib.crc32(data[64:]))
    bc = boot_check(data[64:], dev) if ok else None
    return (f"version {ver.rstrip(b'\0').decode(errors='replace')}, image {plen} bytes, "
            f"crc {pcrc:#010x}, hwid {hwid}: " + ("OK" if ok and not bc else f"INVALID {bc or ''}"))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--device", choices=["52", "1390"])
    ap.add_argument("image", nargs="?")
    ap.add_argument("version", nargs="?")
    ap.add_argument("-o", "--out")
    ap.add_argument("--info")
    ap.add_argument("--test-corrupt", nargs=2, metavar=("NVU", "OUTDIR"))
    a = ap.parse_args()
    if a.info:
        print(info(open(a.info, "rb").read(), a.device))
        return
    if a.test_corrupt:
        good = open(a.test_corrupt[0], "rb").read()
        _, _, hwid, _, _, _, _ = HDR.unpack_from(good)
        dev = a.device or HWID_TO_DEV.get(hwid)
        if not dev:
            sys.exit(f"unknown HWID {hwid}; pass --device 52|1390")
        p = PROFILES[dev]
        os.makedirs(a.test_corrupt[1], exist_ok=True)
        img = good[64:]
        variants = {
            "badcrc": good[:-1] + bytes([good[-1] ^ 1]),
            "short": good[:-512],
            "hwid": make(img, "wrong hwid", hwid=p["wrong_hwid"]),
            "magic": b"X" + good[1:],
            "noboot": make(bytes(len(img)), "no boot header", hwid=p["hwid"]),
        }
        if dev == "1390":
            noa55a = bytearray(img)
            struct.pack_into("<H", noa55a, struct.unpack_from("<I", img, 4)[0] - p["base"], 0xFFFF)
            variants["noa55a"] = make(bytes(noa55a), "no a55a", hwid=p["hwid"])
        for k, v in variants.items():
            open(os.path.join(a.test_corrupt[1], f"bad_{k}.nvu"), "wb").write(v)
            print(f"bad_{k}.nvu  {len(v)} bytes")
        return
    if not (a.device and a.image and a.version):
        ap.error("--device, IMAGE, and VERSION are required")
    img = open(a.image, "rb").read()
    err = boot_check(img, a.device)
    if err:
        sys.exit(f"{a.image}: not a bootable nuvi {a.device} region 0x0e image ({err})")
    p = PROFILES[a.device]
    out = a.out or p["default_out"]
    data = make(img, a.version, p["hwid"])
    open(out, "wb").write(data)
    print(f"{out}: {info(data, a.device)}")


if __name__ == "__main__":
    main()
