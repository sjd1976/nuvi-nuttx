#!/usr/bin/env python3
"""nuvupdate200: in-OS Slot A self-update for the dual-boot Garmin nuvi 200.

Builds an NV20NUTX Slot A payload (64-byte header + LZ4-HC compressed nuttx.bin)
for phys blocks 0x18..0x26 (1.875 MiB max; leaves dual200 @ 0x17, /mnt/cfg @
0x27..0x2e, and stock Garmin 3.60 @ 0x2f..0x4d untouched).

Modes:
  tools/nuvi350/nuvupdate200.py nuttx.bin
      Check mode (default): stages in RAM (0x11c00000), boots nuttx.bin in RAM
      (0x10100000), and runs `home fwu check ram`. Writes NOTHING to NAND.

  tools/nuvi350/nuvupdate200.py nuttx.bin --install --expect-sha256 SHA --confirm write [--reboot]
      Installs Slot A via `/dev/fwupdate` (`home fwu install ram`) with full
      page read-back and CRC32 verification. --reboot sends `reboot 9` so
      dual200 immediately autoboots the new NuttX from NAND Slot A.
"""
import argparse
import hashlib
import pathlib
import re
import struct
import sys
import time
import zlib

import lz4.block
import usb.core
import usb.util
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
import usbshare

VID, PID, EP_OUT, EP_IN = 0x1209, 0x0004, 0x01, 0x81
NUTTX_LOAD = 0x10100000
FWU_BUF = 0x11C00000
SLOT_A_MAX = 15 * 0x20000  # 1,966,080 B (phys 0x18..0x26)
UNIT, MAGIC_OS, SLOT_A_BLK = "200", b"NV20NUTX", 0x18
HDR_FMT = "<8sIIIIIII28s"


def log(*a):
    print(f"nuvupdate{UNIT}:", *a, flush=True)


def build_slot_a(nuttx_raw, label):
    if len(nuttx_raw) < 100000 or (nuttx_raw[3] >> 4) != 0xE:
        sys.exit("nuttx.bin does not look like a valid ARM NuttX image")
    boards = set(re.findall(rb"NUVI-BOARD:(\d+);", nuttx_raw))
    if boards != {UNIT.encode()}:
        sys.exit(f"wrong board marker {sorted(boards)}, expected {UNIT}")

    comp = lz4.block.compress(
        nuttx_raw, mode="high_compression", compression=9, store_size=False
    )
    if lz4.block.decompress(comp, uncompressed_size=len(nuttx_raw)) != nuttx_raw:
        sys.exit("LZ4 round-trip mismatch")

    raw_crc = zlib.crc32(nuttx_raw) & 0xFFFFFFFF
    comp_crc = zlib.crc32(comp) & 0xFFFFFFFF
    hdr = struct.pack(
        HDR_FMT,
        MAGIC_OS,
        1,
        1,
        NUTTX_LOAD,
        len(nuttx_raw),
        raw_crc,
        len(comp),
        comp_crc,
        label.encode("ascii", "replace")[:28],
    )
    slot = hdr + comp
    if len(slot) > SLOT_A_MAX:
        sys.exit(
            f"Slot A payload too large: {len(slot)} B > {SLOT_A_MAX} B "
            "(the next 1 MB is /mnt/cfg)"
        )
    return slot, raw_crc, comp_crc


class Dev:
    def __init__(self, wait=20):
        usbshare.hold()
        self.d = None
        end = time.monotonic() + wait
        while time.monotonic() < end:
            self.d = usb.core.find(idVendor=VID, idProduct=PID)
            if self.d is not None:
                try:
                    usb.util.claim_interface(self.d, 0)
                    break
                except usb.core.USBError:
                    usb.util.dispose_resources(self.d)
                    self.d = None
            time.sleep(0.2)
        if self.d is None:
            sys.exit(f"device {VID:04x}:{PID:04x} not found")
        self.seq = 0

    def close(self):
        try:
            usb.util.dispose_resources(self.d)
        except Exception:
            pass

    def read_raw(self, ms=250):
        try:
            return bytes(self.d.read(EP_IN, 64 * 64, timeout=ms))
        except usb.core.USBTimeoutError:
            return b""
        except usb.core.USBError:
            time.sleep(ms / 1000.0)
            return b""

    def cmd(self, ch, arg=0, addr=0, length=0):
        self.seq = (self.seq + 1) & 0xFFFF
        pkt = struct.pack("<BBHII", ord(ch), arg, self.seq, addr, length)
        self.d.write(EP_OUT, pkt, timeout=2000)
        return self.seq

    def reply(self, seq, want, timeout=3.0):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            buf = self.read_raw(200)
            for i in range(0, len(buf), 64):
                p = buf[i:i + 64]
                if (
                    len(p) >= 4
                    and p[:1] == want
                    and struct.unpack_from("<H", p, 2)[0] == seq
                ):
                    return p
        return None

    def probe_mode(self):
        s = self.cmd("V")
        p = self.reply(s, b"v", 1.2)
        if p is not None and p[1] == 0:
            ver = p[4:].split(b"\x00", 1)[0].decode("ascii", "replace")
            return "mon", ver
        return "nuttx", ""

    def load(self, addr, data):
        s = self.cmd("L", 0, addr, len(data))
        p = self.reply(s, b"l", 3.0)
        if p is None or p[1] != 0:
            sys.exit(f"monitor 'L' refused at {addr:#x}: {p!r}")
        self.d.write(EP_OUT, data, timeout=15000 + len(data) // 40)
        p = self.reply(s, b"l", 15.0)
        if p is None or p[1] != 0x80:
            sys.exit(f"monitor 'L' did not finish at {addr:#x}: {p!r}")
        s = self.cmd("C", 0, addr, len(data))
        p = self.reply(s, b"c", 10.0)
        crc = struct.unpack_from("<I", p, 8)[0] if p else None
        want = zlib.crc32(data) & 0xFFFFFFFF
        if crc != want:
            sys.exit(f"RAM CRC mismatch at {addr:#x}: dev={crc} want={want:#010x}")
        log(f"  loaded {len(data)} B -> {addr:#010x} (crc {crc:#010x} OK)")

    def exec_at(self, addr):
        s = self.cmd("X", 0, addr, 0)
        p = self.reply(s, b"x", 2.0)
        if p is None or p[1] != 0:
            sys.exit(f"monitor 'X' refused at {addr:#x}: {p!r}")

    def nsh_send(self, line):
        data = (line + "\n").encode("ascii")
        for i in range(0, len(data), 60):
            chunk = data[i:i + 60]
            self.d.write(EP_OUT, chunk, timeout=2000)

    def nsh_wait(self, wait_s=10.0, done_substr=None):
        out = bytearray()
        end = time.monotonic() + wait_s
        while time.monotonic() < end:
            buf = self.read_raw(200)
            for i in range(0, len(buf), 64):
                pk = buf[i:i + 64]
                if pk[:1] == b"o":
                    out.extend(pk[4:])
            if out:
                txt = out.decode("utf-8", "replace")
                if done_substr and done_substr in txt:
                    return txt
        return out.decode("utf-8", "replace")


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("nuttx", help=f"nuvi{UNIT}:home nuttx.bin")
    ap.add_argument("--label", default=f"NuttX nuvi{UNIT}:home")
    ap.add_argument("--install", action="store_true", help="write Slot A")
    ap.add_argument("--expect-sha256", default="", help="required Slot A payload sha256 for --install")
    ap.add_argument("--confirm", default="", help="must be 'write' for --install")
    ap.add_argument("--reboot", action="store_true", help="send 'reboot 9' after install")
    a = ap.parse_args()

    nuttx_raw = pathlib.Path(a.nuttx).read_bytes()
    nuttx_sha = hashlib.sha256(nuttx_raw).hexdigest()
    slot_a, raw_crc, comp_crc = build_slot_a(nuttx_raw, a.label)
    slot_sha = hashlib.sha256(slot_a).hexdigest()
    nblks = (len(slot_a) + 0x20000 - 1) // 0x20000

    log(f"nuttx.bin : {len(nuttx_raw)} B  crc={raw_crc:08x}  sha256={nuttx_sha}")
    log(
        f"Slot A    : {len(slot_a)} B ({nblks}/15 blks, phys 0x{SLOT_A_BLK:02x}..0x{SLOT_A_BLK + nblks - 1:02x})  "
        f"crc={comp_crc:08x}  sha256={slot_sha}"
    )

    if a.install:
        if a.confirm != "write":
            sys.exit("--install requires --confirm write")
        if a.expect_sha256.lower() != slot_sha.lower():
            sys.exit(
                f"--expect-sha256 mismatch: got {a.expect_sha256!r}, need {slot_sha}"
            )

    dev = Dev()
    mode, ver = dev.probe_mode()
    if mode != "mon":
        log("device appears to be in NuttX; sending warm reboot into the start menu...")
        dev.nsh_send("")
        dev.nsh_wait(0.5)
        dev.nsh_send("reboot")
        dev.close()
        time.sleep(2.5)
        dev = Dev(wait=15)
        mode, ver = dev.probe_mode()
        if mode != "mon":
            dev.close()
            sys.exit("did not reach the monitor of the start menu after reboot")
    log(f"monitor: {ver}")
    if not ver.startswith("nuvi" + UNIT):
        dev.close()
        sys.exit(f"this is not a nuvi {UNIT}")

    log("staging Slot A payload and RAM-booting nuttx.bin...")
    dev.load(FWU_BUF, slot_a)
    dev.load(NUTTX_LOAD, nuttx_raw)
    dev.exec_at(NUTTX_LOAD)

    # Wait for NuttX prompt
    boot_txt = dev.nsh_wait(12.0, done_substr="home: running")
    for line in boot_txt.splitlines():
        s = line.strip()
        if any(k in s for k in ("nand:", "/mnt/cfg", "sdcard:", "fwupdate", "crash #")):
            print("  " + s)
    if "NuttShell" not in boot_txt and "nsh>" not in boot_txt:
        dev.close()
        sys.exit("NuttX prompt not seen after RAM boot")
    time.sleep(0.5)
    dev.nsh_send("")
    dev.nsh_wait(0.6)

    cmd = "home fwu install ram" if a.install else "home fwu check ram"
    log(f"running: {cmd}")
    dev.nsh_send(cmd)
    res = dev.nsh_wait(90.0 if a.install else 15.0, done_substr="nsh>")
    for line in res.splitlines():
        s = line.strip()
        if s and s != "nsh>":
            print("  " + s)

    want_state = "state=done" if a.install else "state=checked"
    if want_state not in res or "err=0" not in res:
        dev.close()
        sys.exit(f"{cmd} did not report {want_state} err=0")

    if a.install and a.reboot:
        log("sending 'reboot 9' to boot newly flashed Slot A from NAND...")
        dev.nsh_send("reboot 9")
        time.sleep(0.5)

    dev.close()
    log("OK")


if __name__ == "__main__":
    main()
