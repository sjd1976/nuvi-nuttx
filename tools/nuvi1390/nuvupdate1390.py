#!/usr/bin/env python3
"""nuvupdate1390: in-OS self-update of region 0x0e over USB - no loader, no corner-hold.

  tools/nuvi1390/nuvupdate1390 FILE.nvu                       check only (default): nothing is written
  tools/nuvi1390/nuvupdate1390 FILE.nvu --test --confirm "write"        FWU_TEST: write+verify a copy at the
                                                     unused test area (sectors 0x8e00..), region 0x0e untouched
  tools/nuvi1390/nuvupdate1390 FILE.nvu --install --expect-sha256 SHA --confirm "write" [--reboot]
                                                     FWU_REAL: rewrite region 0x0e (sector 0 last, all read back)

FILE.nvu comes from tools/mkupdate.py --device 1390 (header + region 0x0e image, e.g. from tools/nuvi1390/mkboot1390.py);
--expect-sha256 pins the IMAGE inside it (the same sha256 flash_1390.py prints for the .bin).
Steps: unit to the m5 monitor (from NuttX: nsh 'reboot' = warm restart into m5), stream the .nvu to RAM
0x03800000 (m5 'L' + CRC), start the NuttX payload of the NEW image (or --nuttx BIN) from RAM, then
'home fwu check|test|install ram' in nsh: /dev/fwupdate (sta206x_mnand.c) checks everything again and only
then writes.  --reboot: after a successful install, nsh 'reboot 9' (load region 0x0e from flash and jump, no reset) -> boot of the
new image.  If anything fails mid-install the loader recovery stays: corner-hold + tools/nuvi1390/flash_1390.py.
"""
import argparse, hashlib, importlib.util, os, struct, sys, time, zlib
import usb.core, usb.util
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import usbshare

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("mkupdate", os.path.join(HERE, "..", "mkupdate.py"))
mku = importlib.util.module_from_spec(spec); spec.loader.exec_module(mku)

VID, PID, EP_OUT, EP_IN = 0x1209, 0x0002, 0x01, 0x81
FWU_BUF = 0x03800000
NUTTX_LOAD = 0x01000000
PL_OFF = 0x20000                        # payload header in a tools/nuvi1390/mkboot1390.py image
PL_MAGIC = 0x4C50584E                   # "NXPL"


def log(*a):
    print("nuvupdate:", *a, flush=True)


class Dev:
    def __init__(self, wait=20):
        usbshare.hold()
        self.d = None
        end = time.monotonic() + wait
        while time.monotonic() < end:
            self.d = usb.core.find(idVendor=VID, idProduct=PID)
            if self.d is not None:
                try:
                    usb.util.claim_interface(self.d, 0); break
                except usb.core.USBError:
                    usb.util.dispose_resources(self.d); self.d = None
            time.sleep(0.2)
        if self.d is None:
            sys.exit(f"device {VID:04x}:{PID:04x} not found (USB connected? unit on?)")
        self.seq = 0

    def close(self):
        try: usb.util.dispose_resources(self.d)
        except Exception: pass

    def read(self, ms):
        try: return bytes(self.d.read(EP_IN, 64 * 64, timeout=ms))
        except usb.core.USBTimeoutError: return b""
        except usb.core.USBError: time.sleep(ms / 1000); return b""     # re-enumerating

    def mode(self):
        """'m5' if the monitor's heartbeat ('h', every ~2 s) shows up, else 'nuttx'."""
        end = time.monotonic() + 3.0
        while time.monotonic() < end:
            buf = self.read(300)
            for i in range(0, len(buf), 64):
                if buf[i:i + 1] == b"h": return "m5"
                if buf[i:i + 1] == b"o": return "nuttx"
        return "nuttx"

    # ---- m5 command protocol (nuvimon v9)
    def cmd(self, t, arg=0, addr=0, length=0):
        self.seq = (self.seq + 1) & 0xffff
        self.d.write(EP_OUT, struct.pack("<BBHII", ord(t), arg, self.seq, addr, length), timeout=1000)
        return self.seq

    def reply(self, seq, want, timeout=3.0):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            buf = self.read(300)
            for i in range(0, len(buf), 64):
                p = buf[i:i + 64]
                if len(p) >= 4 and p[:1] == want and struct.unpack_from("<H", p, 2)[0] == seq:
                    return p
        return None

    def load(self, addr, data):
        s = self.cmd("L", 0, addr, len(data))
        p = self.reply(s, b"l")
        if p is None or p[1] != 0: sys.exit(f"m5 'L' refused: {p!r}")
        self.d.write(EP_OUT, data, timeout=10000 + len(data) // 50)
        p = self.reply(s, b"l", 10.0)
        if p is None or p[1] != 0x80: sys.exit(f"m5 'L' failed: {p!r}")
        s = self.cmd("C", 0, addr, len(data))
        p = self.reply(s, b"c", 10.0)
        crc = struct.unpack_from("<I", p, 8)[0] if p else None
        want = zlib.crc32(data) & 0xffffffff
        if crc != want: sys.exit(f"RAM CRC mismatch at {addr:#x}: device {crc} file {want:#010x}")
        log(f"  {len(data)} bytes -> {addr:#010x}, crc {crc:#010x} OK")

    # ---- NuttX console ('o' packets in, raw bytes out)
    def console(self, line, until, timeout):
        self.read(50)
        data = (line + "\n").encode()
        try:
            for i in range(0, len(data), 64):
                self.d.write(EP_OUT, data[i:i + 64], timeout=1000)
        except usb.core.USBError:
            return ""
        out = b""; end = time.monotonic() + timeout
        while time.monotonic() < end:
            buf = self.read(300)
            for i in range(0, len(buf), 64):
                if buf[i:i + 1] == b"o": out += buf[i + 4:i + 64]
            if until and until(out.decode("latin-1")): break
        return out.decode("latin-1")


def to_m5():
    d = Dev()
    m = d.mode()
    if m == "m5":
        log("unit is in the m5 monitor"); return d
    log("unit runs NuttX: nsh 'reboot' (warm restart into m5)")
    d.console("reboot", None, 1.0); d.close(); time.sleep(3)
    d = Dev(30)
    if d.mode() != "m5": sys.exit("no m5 heartbeat after the warm restart")
    log("unit is in the m5 monitor"); return d


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("nvu")
    g = ap.add_mutually_exclusive_group()
    g.add_argument("--test", action="store_true", help="FWU_TEST: write the unused test area, not region 0x0e")
    g.add_argument("--install", action="store_true", help="FWU_REAL: rewrite region 0x0e")
    ap.add_argument("--expect-sha256", help="sha256 of the image inside the .nvu (required for --install)")
    ap.add_argument("--confirm", default="", help='must be "write" for --test/--install')
    ap.add_argument("--nuttx", help="run this NuttX bin as the installer instead of the image's own payload")
    ap.add_argument("--no-host-check", action="store_true",
                    help="check mode only: send even an invalid file, to test the unit's own checks")
    ap.add_argument("--reboot", action="store_true", help="after a good install: full reboot into the new image")
    a = ap.parse_args()

    nvu = open(a.nvu, "rb").read()
    st = mku.info(nvu, expect_device="1390")
    img = nvu[64:]
    sha = hashlib.sha256(img).hexdigest()
    log(f"{a.nvu}: {st}")
    log(f"image sha256 {sha}")
    if a.no_host_check and (a.test or a.install):
        sys.exit("--no-host-check is for check mode only")
    if not st.endswith(": OK") and not a.no_host_check:
        sys.exit("update file is not valid - nothing done")
    if len(nvu) > 0x300000 + 64: sys.exit("update file > 3 MB (room before the Garmin slot and in the test area)")
    op = "install" if a.install else "test" if a.test else "check"
    if op != "check" and a.confirm != "write":
        sys.exit(f'--{op} writes the moviNAND: needs --confirm "write" (owner approval for this image)')
    if op == "install" and (a.expect_sha256 or "").lower() != sha:
        sys.exit("--install needs --expect-sha256 matching the image sha256 above")

    if a.nuttx:
        nx = open(a.nuttx, "rb").read(); what = a.nuttx
    else:
        magic, ln, crc, load = struct.unpack_from("<4I", img, PL_OFF)
        nx = img[PL_OFF + 16:PL_OFF + 16 + ln]
        if magic != PL_MAGIC or load != NUTTX_LOAD or len(nx) != ln or zlib.crc32(nx) != crc:
            sys.exit("image has no NuttX payload (not from mkboot1390.py): give --nuttx BIN")
        what = "the image's own NuttX payload"
    if NUTTX_LOAD + len(nx) > FWU_BUF: sys.exit("NuttX payload overlaps the update buffer")

    d = to_m5()
    log(f"staging the update file at {FWU_BUF:#x}")
    d.load(FWU_BUF, nvu)
    log(f"loading {what} ({len(nx)} bytes) at {NUTTX_LOAD:#x}")
    d.load(NUTTX_LOAD, nx)
    s = d.cmd("X", 0, NUTTX_LOAD)
    p = d.reply(s, b"x")
    if p is None or p[1] != 0: sys.exit(f"m5 'X' refused: {p!r}")
    d.close()
    log("NuttX starting; waiting for nsh")
    time.sleep(4)
    d = Dev(30)
    ok = False
    for _ in range(15):
        if "NUVUPD_UP" in d.console("echo NUVUPD_UP", lambda o: "NUVUPD_UP\r" in o or "NUVUPD_UP\n" in o, 2.0):
            ok = True; break
        time.sleep(1)
    if not ok: sys.exit("NuttX console did not answer")
    # The BC5/launcher come up in parallel; the update itself does not depend on them.
    timeout = 30 if op == "check" else 600
    out = d.console(f"home fwu {op} ram", lambda o: "\nfwu: " in o and "state=" in o.split("\nfwu: ")[-1], timeout)
    print(out.strip(), flush=True)
    res = [l for l in out.splitlines() if l.startswith("fwu: ") and "->" in l]
    good = bool(res) and res[-1].rstrip().endswith("-> 0")
    stline = [l for l in out.splitlines() if l.startswith("state=")]
    if op == "check":
        log("CHECK " + ("PASSED: the unit accepts this update" if good else "FAILED") + " - nothing was written")
    else:
        log(f"{op.upper()} " + ("DONE" if good else "FAILED") + (f": {stline[-1]}" if stline else ""))
        if not good and op == "install":
            log("if 'bootable=0' above: region 0x0e is not bootable now - recover with corner-hold + "
                "tools/nuvi1390/flash_1390.py (or re-run this install)")
    if good and op == "install" and a.reboot:
        # 'reboot 9' = the installer NuttX reads region 0x0e back from flash, checks it and jumps to it
        # like the loader (no SP805: its reset after NuttX ends in the loader's sleep path, 2026-12-18).
        log("rebooting: nsh 'reboot 9' -> installed image from flash -> m5 countdown -> NuttX")
        try:
            d.console("reboot 9", None, 1.0)
        except Exception:
            pass                                  # the unit drops off USB while it restarts
        try:
            d.close()
        except Exception:
            pass
        log("the new image boots in ~5 s (m5 countdown, then NuttX)")
    sys.exit(0 if good else 1)


if __name__ == "__main__":
    main()
