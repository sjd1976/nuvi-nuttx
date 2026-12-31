#!/usr/bin/env python3
"""Push a binary file to /mnt/garmin/... on a nuvi 1390 over USB NSH (1209:0002).

Auto-detects /mnt/garmin/bin/usbrecv for fast framed binary transfers with
per-block CRC32 verification. Falls back to pure-ASCII base64 chunks +
`home b64dec` when usbrecv is not yet installed.
"""
import argparse
import base64
import os
import re
import struct
import sys
import time
import zlib

import usb.core
import usb.util
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import usbshare

VID, PID, EP_OUT, EP_IN = 0x1209, 0x0002, 0x01, 0x81
TMP_B64 = "/mnt/garmin/.push.b64"
FAST_BLOCK = 180


class NshUsb:
    def __init__(self, wait=10.0):
        usbshare.hold()
        end = time.monotonic() + wait
        self.dev = None
        while time.monotonic() < end and self.dev is None:
            self.dev = usb.core.find(idVendor=VID, idProduct=PID)
            if self.dev is None:
                time.sleep(0.05)
        if self.dev is None:
            sys.exit(f"pushfile1390: device {VID:04x}:{PID:04x} not found")
        usb.util.claim_interface(self.dev, 0)
        self.drain()

    def _read_chunk(self, timeout_ms=100):
        try:
            buf = bytes(self.dev.read(EP_IN, 64 * 64, timeout=timeout_ms))
        except usb.core.USBTimeoutError:
            return b""
        out = bytearray()
        for i in range(0, len(buf), 64):
            pk = buf[i:i + 64]
            if pk[:1] == b"o":
                out.extend(pk[4:])
        return bytes(out)

    def drain(self):
        while self._read_chunk(40):
            pass

    def write_raw(self, data, slice_sz=56, delay_s=0.002):
        for i in range(0, len(data), slice_sz):
            self.dev.write(EP_OUT, data[i:i + slice_sz], timeout=2000)
            if i + slice_sz < len(data) and delay_s > 0:
                time.sleep(delay_s)

    def run(self, cmd, timeout=10.0):
        line = (cmd + "\n").encode("ascii")
        if len(line) > 78:
            raise ValueError(f"command too long for NSH ({len(line)} B): {cmd}")
        self.write_raw(line, slice_sz=60, delay_s=0.002)
        end = time.monotonic() + timeout
        out = bytearray()
        while time.monotonic() < end:
            c = self._read_chunk(100)
            if c:
                out.extend(c)
                if out.endswith(b"nsh> "):
                    break
        return out.decode("latin-1")

    def read_until(self, needle, timeout=10.0):
        end = time.monotonic() + timeout
        out = bytearray()
        while time.monotonic() < end:
            c = self._read_chunk(50)
            if c:
                out.extend(c)
                if needle in out:
                    return bytes(out)
        return bytes(out)


def push_fast(nsh, data, dst):
    local_crc = zlib.crc32(data) & 0xFFFFFFFF
    cmd = f"usbrecv {dst}\n".encode("ascii")
    nsh.drain()
    nsh.write_raw(cmd, slice_sz=60, delay_s=0.002)
    hdr = nsh.read_until(b"USBRECV READY", timeout=10.0)
    if b"USBRECV READY" not in hdr:
        sys.exit(f"pushfile1390: usbrecv did not start:\n{hdr.decode('latin-1', 'replace')}")

    total_blocks = (len(data) + FAST_BLOCK - 1) // FAST_BLOCK
    t0 = time.monotonic()
    for idx in range(total_blocks):
        chunk = data[idx * FAST_BLOCK:(idx + 1) * FAST_BLOCK]
        bcrc = zlib.crc32(chunk) & 0xFFFFFFFF
        frame = b"\xa5\x5a" + struct.pack("<H", len(chunk)) + chunk + struct.pack("<I", bcrc)
        for attempt in range(5):
            nsh.write_raw(frame, slice_sz=56, delay_s=0.002)
            ack = nsh.read_until(b"A", timeout=2.5)
            if b"A" in ack:
                break
            if attempt == 4:
                sys.exit(f"pushfile1390: block {idx}/{total_blocks} failed after 5 tries (got {ack!r})")
        if (idx + 1) == total_blocks or ((idx + 1) % 200) == 0:
            pct = (idx + 1) * 100 // total_blocks
            rate = ((idx + 1) * FAST_BLOCK) / max(time.monotonic() - t0, 0.001) / 1024.0
            print(f"  [{idx + 1}/{total_blocks}] {pct}% ({rate:.1f} KB/s)", flush=True)

    # EOF frame (len = 0)
    eof_crc = zlib.crc32(b"") & 0xFFFFFFFF
    eof = b"\xa5\x5a\x00\x00" + struct.pack("<I", eof_crc)
    nsh.write_raw(eof, slice_sz=56, delay_s=0.002)
    res_b = nsh.read_until(b"nsh> ", timeout=10.0)
    res = res_b.decode("latin-1", "replace")
    m = re.search(r"USBRECV OK (\d+) crc32=([0-9a-fA-F]{8})", res)
    if not m:
        sys.exit(f"pushfile1390: fast finish failed:\n{res}")
    rsize = int(m.group(1))
    rcrc = int(m.group(2), 16)
    if rsize != len(data) or rcrc != local_crc:
        sys.exit(
            f"pushfile1390: MISMATCH local=({len(data)}, {local_crc:08x}) "
            f"remote=({rsize}, {rcrc:08x})"
        )
    dt = time.monotonic() - t0
    print(f"OK in {dt:.1f}s ({rsize} B, {rsize / max(dt, 0.001) / 1024:.1f} KB/s, crc32={rcrc:08x})")


def push_b64(nsh, data, dst):
    local_crc = zlib.crc32(data) & 0xFFFFFFFF
    b64 = base64.b64encode(data).decode("ascii")
    nsh.run(f"rm {TMP_B64}")

    chunk_sz = 36
    total = (len(b64) + chunk_sz - 1) // chunk_sz
    t0 = time.monotonic()
    for i in range(0, len(b64), chunk_sz):
        chunk = b64[i:i + chunk_sz]
        nsh.run(f"echo {chunk} >> {TMP_B64}", timeout=5.0)
        idx = i // chunk_sz + 1
        if idx == total or (idx % 50) == 0:
            print(f"  [{idx}/{total}] {idx * 100 // total}%", flush=True)

    res = nsh.run(f"home b64dec {TMP_B64} {dst}", timeout=20.0)
    nsh.run(f"rm {TMP_B64}")
    m = re.search(r"b64dec: OK (\d+) crc32=([0-9a-fA-F]{8})", res)
    if not m:
        sys.exit(f"pushfile1390: decode failed:\n{res}")
    rsize = int(m.group(1))
    rcrc = int(m.group(2), 16)
    if rsize != len(data) or rcrc != local_crc:
        sys.exit(
            f"pushfile1390: MISMATCH local=({len(data)}, {local_crc:08x}) "
            f"remote=({rsize}, {rcrc:08x})"
        )
    print(f"OK in {time.monotonic() - t0:.1f}s ({rsize} B, crc32={rcrc:08x})")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--fast", action="store_true", help="Force usbrecv fast mode")
    ap.add_argument("--b64", action="store_true", help="Force base64 mode")
    ap.add_argument("src", help="Local binary file to upload")
    ap.add_argument("dst", help="Remote path on device (e.g. /mnt/garmin/bin/hello)")
    args = ap.parse_args()

    data = open(args.src, "rb").read()
    local_crc = zlib.crc32(data) & 0xFFFFFFFF
    parent = os.path.dirname(args.dst)

    print(f"pushing {args.src} ({len(data)} B, crc32={local_crc:08x}) -> {args.dst}")
    nsh = NshUsb()
    if parent and parent not in ("/", "/mnt", "/mnt/garmin"):
        nsh.run(f"mkdir {parent}")

    use_fast = args.fast
    if not args.fast and not args.b64:
        chk = nsh.run("ls /mnt/garmin/bin/usbrecv", timeout=5.0)
        use_fast = "No such file" not in chk and "usbrecv" in chk and "failed" not in chk

    if use_fast:
        push_fast(nsh, data, args.dst)
    else:
        push_b64(nsh, data, args.dst)


if __name__ == "__main__":
    main()
