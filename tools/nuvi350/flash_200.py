#!/usr/bin/env python3
"""Garmin nuvi 200 preboot-loader region flasher (Linux, pyusb).

Adapted from tools/nuvi1390/flash_1390.py for the nuvi 200 (HWID 660, sw 3.60,
OMAP16xx). Uses the same Garmin USB flash loader protocol (app type 20) with
automatic USB endpoint discovery (nuvi 200 uses out=0x03, int=0x82, bulk_in=0x81).

Protocol:
  All packets: Garmin USB header <B type,3x,H id,2x,I size> + payload; app layer type = 20.
    0x4b  begin/erase   payload: u8 region          -> ALWAYS status 0x4a (u16) after the erase
    0x24  data          payload: u32 offset + bytes -> nothing on success; status 0x4a on error
    0x2d  end/flush     payload: (none)             -> nothing
    cmd 8 power off     Command packet id 10, u16 8 (optional, --power-off)
  Progress is confirmed with Product-Request (0xfe) sync barriers, not Acks.

NUVI 200 HEADER CONVENTION:
    word[0] @0x00 = ARM entry branch 0xea000002
    word[1] @0x04 = absolute link pointer -> trailing 0xa55a marker
    word[2] @0x08 = absolute link pointer -> HWID halfword   (nuvi 200 HWID = 660 = 0x0294)
    word[3] @0x0c = absolute link pointer -> version halfword (nuvi 200 ver 3.60 = 360 = 0x0168)
    IMAGE_BASE = 0x10040000; file offset = link pointer - IMAGE_BASE.

Modes:
  negative  A single 0x24 with NO region selected and an out-of-bounds offset -> status 1 (or 0xb).
  refused   0x4b on a loader-refused region (0x0d) -> status 1, no erase.
  full      0x4b region -> 0x24 x N -> 0x2d  (erase + write; the real flash).

SAFETY:
  * Region whitelist = {0x0e} (System Software, max 7,208,960 B = 55 x 128 KB blocks).
  * Forbids 0x05, 0x0c, 0x10, 0x22, 0x29, 0x2b, 0x2d, 0x4a, 0x4b.
  * Dry-run by default. --live requires exact confirmation phrase; live full also requires --expect-sha256.
  * Every packet in/out logged; abort on first unexpected status.
"""
import argparse
import datetime
import hashlib
import os
import pathlib
import struct
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

VID, PID = 0x091E, 0x0003
DEFAULT_EP_OUT, DEFAULT_EP_INT, DEFAULT_EP_BULK_IN = 0x03, 0x82, 0x81
APP = 20
PID_BEGIN, PID_DATA, PID_END, PID_STATUS, PID_ACK, PID_CMD = 0x4B, 0x24, 0x2D, 0x4A, 6, 10
CMD_POWER_OFF = 8

ALLOWED_REGIONS = {0x0E}
FORBIDDEN_REGIONS = {
    0x05: "Boot Block",
    0x0C: "Boot Block code",
    0x10: "Splash",
    0x22: "Unit config",
    0x29: "NVRAM",
    0x2B: "X-Loader",
    0x2D: "Metadata",
    0x4A: "boot-block staging 'J'",
    0x4B: "boot-block staging 'K'",
}
MODEL = "nuvi 200"          # flash_350.py sets its own values for these
ENTER = "hold power slide switch LEFT + press RESET"
HWID = 660                  # 0x0294, "nuvi 2xx Series"
VER = 360                   # 0x0168, "3.60"
IMAGE_BASE = 0x10040000
MAX_REGION_0E_LEN = 0x6E0 * 4096  # 7,208,960 B (55 * 128 KB blocks)

KNOWN_IMAGES = {
    "d63ab99d296d780810b17822aea89e957a3a9b5ee35d2fc1666f5c2c7211e007":
        "nuvi 200 stock System Software (region 0x0e), HWID 660, ver 3.60",
}
STATUS_TEXT = {
    0: "OK",
    1: "refused / unknown region",
    2: "erase size mismatch",
    3: "short write",
    4: "out of bounds",
    0xB: "unknown region / out of bounds",
}
NEG_OFFSET = 0xFFFFFFF0
LOADER_REFUSED_REGIONS = {0x0D}   # flag 0x02 at 0x10022a34 in rgn_05_bootblock.bin
REFUSED_TEST_REGION = 0x0D
MODES = ["negative", "refused", "full"]
LIVE_ALLOWED = True                # flash_350.py: False
CAPTURES = "nuvi200"

LOG = []


def log(msg):
    line = f"{time.monotonic():10.3f}  {msg}"
    print(line, flush=True)
    LOG.append(line)


def pkt(ptype, pid, data=b""):
    return struct.pack("<B3xH2xI", ptype, pid, len(data)) + data


def parse(buf):
    out, off = [], 0
    while off + 12 <= len(buf):
        t, i, n = struct.unpack_from("<B3xH2xI", buf, off)
        out.append((t, i, bytes(buf[off + 12: off + 12 + n])))
        off += 12 + n
    return out


def short(p, n=16):
    return p[:12 + n].hex() + ("…" if len(p) > 12 + n else "")


def discover_endpoints(dev, usb_util):
    ep_out = ep_int = ep_bulk_in = None
    intf = dev.get_active_configuration()[(0, 0)]
    for ep in intf:
        d = usb_util.endpoint_direction(ep.bEndpointAddress)
        t = usb_util.endpoint_type(ep.bmAttributes)
        if d == usb_util.ENDPOINT_OUT and t == usb_util.ENDPOINT_TYPE_BULK and ep_out is None:
            ep_out = ep.bEndpointAddress
        elif d == usb_util.ENDPOINT_IN and t == usb_util.ENDPOINT_TYPE_INTR and ep_int is None:
            ep_int = ep.bEndpointAddress
        elif d == usb_util.ENDPOINT_IN and t == usb_util.ENDPOINT_TYPE_BULK and ep_bulk_in is None:
            ep_bulk_in = ep.bEndpointAddress
    return (
        DEFAULT_EP_OUT if ep_out is None else ep_out,
        DEFAULT_EP_INT if ep_int is None else ep_int,
        DEFAULT_EP_BULK_IN if ep_bulk_in is None else ep_bulk_in,
    )


def preflight(img, region, expect_sha):
    problems = []
    if region in FORBIDDEN_REGIONS:
        sys.exit(f"REFUSED: region {region:#04x} is {FORBIDDEN_REGIONS[region]} — never written by this tool.")
    if region not in ALLOWED_REGIONS:
        sys.exit(f"REFUSED: region {region:#04x} is not in the whitelist {sorted(hex(r) for r in ALLOWED_REGIONS)}.")
    u32 = lambda o: struct.unpack_from("<I", img, o)[0]
    u16 = lambda o: struct.unpack_from("<H", img, o)[0]
    sha = hashlib.sha256(img).hexdigest()
    log(f"image: {len(img)} bytes, sha256 {sha} ({KNOWN_IMAGES.get(sha, 'UNKNOWN image')})")
    if len(img) % 2:
        problems.append("odd length (loader read-modify-writes odd bytes; refuse)")
    if len(img) > MAX_REGION_0E_LEN:
        problems.append(f"image too large: {len(img)} > {MAX_REGION_0E_LEN} bytes ({MAX_REGION_0E_LEN >> 17} x 128 KB blocks)")
    if len(img) < 16:
        problems.append("image too short for header")
    else:
        w0 = u32(0)
        if w0 != 0xEA000002:
            problems.append(f"word[0] entry {w0:#010x} != 0xea000002 (expected ARM branch)")
        p_a, p_h, p_v = u32(4), u32(8), u32(12)
        oa, oh, ov = p_a - IMAGE_BASE, p_h - IMAGE_BASE, p_v - IMAGE_BASE
        if not (0 <= oa <= len(img) - 2 and 0 <= oh <= len(img) - 2 and 0 <= ov <= len(img) - 2):
            problems.append(
                f"{MODEL} header pointers out of range for base {IMAGE_BASE:#x} "
                f"(A55A={p_a:#x}, HWID={p_h:#x}, VER={p_v:#x})"
            )
        else:
            if u16(oa) != 0xA55A:
                problems.append(f"0xa55a marker mismatch at @{oa:#x}: got {u16(oa):#06x}")
            if u16(oh) != HWID:
                problems.append(f"HWID mismatch at @{oh:#x}: got {u16(oh)}, expected {HWID}")
            if u16(ov) != VER:
                problems.append(f"VER mismatch at @{ov:#x}: got {u16(ov)}, expected {VER}")
            if max(p_h, p_v) >= p_a:
                problems.append("HWID/VER pointers must sit before 0xa55a end marker")
            if not problems:
                log(
                    f"header OK ({MODEL} convention): base {IMAGE_BASE:#x} | "
                    f"0xa55a @{oa:#x}, HWID {HWID} @{oh:#x}, VER {VER} @{ov:#x}"
                )
    if expect_sha and sha != expect_sha.lower():
        problems.append(f"sha256 != expected {expect_sha}")
    if problems:
        sys.exit("PRE-FLIGHT FAILED:\n  - " + "\n  - ".join(problems))
    return sha


class Dry:
    live = False

    def __init__(self):
        self.sent = 0
        self.bytes = 0

    def send(self, name, p, verbose):
        self.sent += 1
        self.bytes += len(p)
        if verbose:
            log(f"DRY OUT {name}: {short(p)}")

    def wait_reply(self, *a, **k):
        return 0

    def sync(self, label, *a, **k):
        self.send(f"sync ({label}): Product Request", pkt(APP, 0xFE), False)
        return 0

    def product_id(self):
        self.send("identity check: Product Request", pkt(APP, 0xFE), True)
        return HWID, VER


class Live:
    live = True

    def __init__(self, wait, raw=False):
        self.raw = raw
        import usb.core
        import usb.util
        self.usb, self.util = usb, usb.util
        log(f"waiting up to {wait:.0f}s for {VID:04x}:{PID:04x} ({ENTER}) ...")
        end = time.monotonic() + wait
        self.dev = None
        while time.monotonic() < end and not self.dev:
            self.dev = usb.core.find(idVendor=VID, idProduct=PID)
            time.sleep(0.01)
        if not self.dev:
            sys.exit("device not seen")
        if self.dev.is_kernel_driver_active(0):
            self.dev.detach_kernel_driver(0)
        self.util.claim_interface(self.dev, 0)
        self.ep_out, self.ep_int, self.ep_bulk_in = discover_endpoints(self.dev, self.util)
        log(
            f"claimed bus {self.dev.bus} addr {self.dev.address} "
            f"(ep out=0x{self.ep_out:02x} int=0x{self.ep_int:02x} bulk_in=0x{self.ep_bulk_in:02x})"
        )
        self.pending = []

    def send(self, name, p, verbose):
        if verbose:
            log(f"OUT {name}: {short(p)}")
        self.dev.write(self.ep_out, p, timeout=2000)

    def read_packets(self, timeout_s):
        end = time.monotonic() + timeout_s
        first = True
        while True:
            if self.pending:
                return self.pending.pop(0)
            if not first and time.monotonic() >= end:
                return None
            first = False
            for ep, size in ((self.ep_int, 64), (self.ep_bulk_in, 4096)):
                poll_ms = max(1, min(20, int((end - time.monotonic()) * 1000)))
                try:
                    buf = bytes(self.dev.read(ep, size, timeout=poll_ms))
                except self.usb.core.USBTimeoutError:
                    continue
                if buf:
                    if self.raw:
                        log(f"RAW ep{ep:02x} {buf.hex()}")
                    used = 0
                    for t, i, d in parse(buf):
                        used += 12 + len(d)
                        if (t, i) == (0, 2):  # Data Available notification
                            continue
                        self.pending.append((t, i, d))
                    if used != len(buf):
                        log(f"WARN ep{ep:02x}: {len(buf) - used} trailing bytes not parsed")

    def wait_reply(self, pid, after, timeout_s, verbose, need_status, status_grace=0.0):
        deadline = time.monotonic() + (timeout_s if need_status else status_grace)
        while True:
            r = self.read_packets(max(0.0, deadline - time.monotonic()))
            if r is None:
                if need_status:
                    log(f"TIMEOUT after {after}: no status")
                    return None
                return 0
            t, i, d = r
            if i == PID_ACK:
                continue
            if i == PID_STATUS and len(d) >= 2:
                if verbose:
                    log(f"IN  type={t} id={i:#x} data={d.hex()}")
                return struct.unpack_from("<H", d)[0]
            if i in (0xFD, 0xFF):
                continue
            log(f"IN  (unexpected) type={t} id={i:#x} data={d.hex()}")

    def sync(self, label, timeout_s=5.0):
        self.send(f"sync ({label}): Product Request", pkt(APP, 0xFE), False)
        deadline = time.monotonic() + timeout_s
        while True:
            r = self.read_packets(max(0.0, deadline - time.monotonic()))
            if r is None:
                log(f"SYNC TIMEOUT ({label})")
                return None
            t, i, d = r
            if i == PID_ACK:
                continue
            if i == PID_STATUS and len(d) >= 2:
                code = struct.unpack_from("<H", d)[0]
                log(f"IN  status {code:#x} before sync reply ({label})")
                return code
            if i == 0xFF:
                return 0
            if i == 0xFD:
                continue
            log(f"IN  (unexpected) type={t} id={i:#x} data={d.hex()}")

    def product_id(self, timeout_s=3.0):
        self.send("identity check: Product Request", pkt(APP, 0xFE), True)
        deadline = time.monotonic() + timeout_s
        while True:
            r = self.read_packets(max(0.0, deadline - time.monotonic()))
            if r is None:
                return None
            t, i, d = r
            if i == 0xFF and len(d) >= 4:
                return struct.unpack_from("<HH", d)

    def close(self):
        try:
            self.util.release_interface(self.dev, 0)
        except Exception:
            pass
        self.util.dispose_resources(self.dev)


def check(code, what):
    txt = STATUS_TEXT.get(code, "unknown") if code is not None else "no reply"
    return code == 0, f"{what}: status {code if code is None else hex(code)} ({txt})"


def run_negative(io):
    io.send("Start Session", pkt(0, 5), True)
    if io.live:
        r = io.read_packets(1.0)
        log(f"IN  {r[0]}/{r[1]:#x} {r[2].hex()}" if r else "no session reply")
    p = pkt(APP, PID_DATA, struct.pack("<I", NEG_OFFSET) + b"\x00\x00")
    io.send(f"0x24 data, NO region selected, offset {NEG_OFFSET:#x}, 2 bytes", p, True)
    code = io.wait_reply(PID_DATA, "negative 0x24", 3.0, True, need_status=True)
    if io.live:
        if code == 1:
            log("PASS: status 0x1 (unknown region / refused, as expected on nuvi 200 boot block)")
            return True
        if code == 0xB:
            log("PASS (note: got 0xb instead of 0x1): unknown region / out of bounds")
            return True
        log(f"UNEXPECTED: status {code if code is None else hex(code)} (expected 0x1 or 0xb)")
        return False
    return True


def run_refused(io):
    r = REFUSED_TEST_REGION
    assert r in LOADER_REFUSED_REGIONS and r not in ALLOWED_REGIONS and r not in FORBIDDEN_REGIONS
    io.send("Start Session", pkt(0, 5), True)
    if io.live:
        x = io.read_packets(1.0)
        log(f"IN  {x[0]}/{x[1]:#x} {x[2].hex()}" if x else "no session reply")
    io.send(
        f"0x4b begin on LOADER-REFUSED region {r:#04x} (expect refusal, no erase)",
        pkt(APP, PID_BEGIN, bytes([r])),
        True,
    )
    code = io.wait_reply(PID_BEGIN, "refused 0x4b", 10.0, True, need_status=True)
    if io.live:
        end = time.monotonic() + 0.5
        while (x := io.read_packets(max(0, end - time.monotonic()))) is not None:
            log(f"IN  (after status) type={x[0]} id={x[1]:#x} data={x[2].hex()}")
        if code == 1:
            log("PASS: status 1 (refused) — packet layer, reply channel and flag check confirmed on this loader")
            return True
        if code == 0:
            log("ALARM: status 0 — loader ACCEPTED an erase of region 0x0d. Flag reading was wrong. Stop and review.")
        else:
            log(f"UNEXPECTED: status {code if code is None else hex(code)} (expected 1)")
        return False
    return True


def run_full(io, img, region, chunk, sync_every):
    io.send("Start Session", pkt(0, 5), True)
    if io.live:
        r = io.read_packets(1.0)
        log(f"IN  {r[0]}/{r[1]:#x} {r[2].hex()}" if r else "no session reply")
    ident = io.product_id()
    if ident is None or ident[0] != HWID:
        log(
            f"REFUSED before erase: connected loader reports product {ident[0] if ident else 'nothing'}, "
            f"expected {HWID} ({MODEL}). Wrong unit? Nothing was erased."
        )
        return False
    log(f"identity OK: product {ident[0]}, software {ident[1] / 100:.2f}")
    io.send(f"0x4b begin/erase region {region:#04x}", pkt(APP, PID_BEGIN, bytes([region])), True)
    ok, msg = check(io.wait_reply(PID_BEGIN, "0x4b", 60.0, True, need_status=True), "begin/erase")
    log(msg)
    if not ok:
        return False
    if io.live:
        log(">>> erase accepted — loader is now locked in update mode; you may release the power switch/button.")
    n = (len(img) + chunk - 1) // chunk
    t0 = time.monotonic()
    syncs = 0
    for k in range(n):
        off = k * chunk
        data = img[off:off + chunk]
        verbose = k < 3 or k == n - 1
        io.send(
            f"0x24 data #{k + 1}/{n} offset {off:#x} len {len(data)}",
            pkt(APP, PID_DATA, struct.pack("<I", off) + data),
            verbose,
        )
        code = io.wait_reply(PID_DATA, f"0x24 @{off:#x}", 0, verbose, need_status=False)
        if code != 0:
            ok, msg = check(code, f"data @{off:#x}")
            log("ABORT " + msg)
            return False
        if (k + 1) % sync_every == 0 or k == n - 1:
            code = io.sync(f"after data #{k + 1}")
            syncs += 1
            if code != 0:
                ok, msg = check(code, f"sync after data @{off:#x}")
                log("ABORT " + msg)
                return False
        if io.live and (k % 2000 == 0) and k:
            rate = off / (time.monotonic() - t0) / 1024
            log(f"progress {off * 100 // len(img)}%  ({rate:.0f} KiB/s)")
    log(f"all {n} data packets confirmed processed ({syncs} sync barriers, no error status)")
    io.send("0x2d end/flush", pkt(APP, PID_END), True)
    code = io.wait_reply(PID_END, "0x2d", 0, True, need_status=False)
    if code == 0:
        code = io.sync("after 0x2d end/flush", timeout_s=30.0)
    ok, msg = check(code, "end/flush (flush result itself is not reported by the loader)")
    log(msg)
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter, allow_abbrev=False)
    ap.add_argument("mode", choices=MODES)
    ap.add_argument("image", nargs="?", help="image file (full mode)")
    ap.add_argument("--region", type=lambda s: int(s, 0), default=0x0E)
    ap.add_argument("--chunk", type=lambda s: int(s, 0), default=0x100, help="data bytes per 0x24 packet (even)")
    ap.add_argument("--expect-sha256")
    ap.add_argument("--live", action="store_true", help="actually talk to the device")
    ap.add_argument("--power-off", action="store_true", help="send Command 8 (power off) at the end")
    ap.add_argument(
        "--confirm",
        help='live-mode confirmation phrase ("negative test", "refused test", or "write region 0x0e")',
    )
    ap.add_argument("--wait", type=float, default=300)
    ap.add_argument("--raw", action="store_true", help="log every raw USB IN transfer")
    ap.add_argument("--sync-every", type=int, default=16, help="data packets between Product-Request sync barriers")
    ap.add_argument("--out", default=os.path.join(ROOT, "captures", CAPTURES))
    a = ap.parse_args()
    if a.live and not LIVE_ALLOWED:
        sys.exit("this unit's factory loader cannot write region 0x0e: dry run only")
    if a.chunk <= 0 or a.chunk % 2 or a.chunk > 0x1000:
        sys.exit("--chunk must be even, 2..4096")

    img = None
    if a.mode == "full":
        if not a.image:
            sys.exit("full mode needs an image")
        if a.live and not a.expect_sha256:
            sys.exit("live full mode requires --expect-sha256")
        img = pathlib.Path(a.image).read_bytes()
        preflight(img, a.region, a.expect_sha256)
        log(f"plan: region {a.region:#04x}, {len(img)} B in {(len(img) + a.chunk - 1) // a.chunk} x 0x24 packets of {a.chunk} B")

    if a.live:
        what = {
            "full": f"ERASE AND WRITE region {a.region:#04x} with {a.image}",
            "negative": "send ONE non-writing 0x24 probe (no region, out-of-bounds offset)",
            "refused": f"send ONE 0x4b for loader-refused region {REFUSED_TEST_REGION:#04x} (expect refusal)",
        }[a.mode]
        print(f"\nLIVE MODE: about to {what}.")
        phrase = {"full": "write region 0x0e", "negative": "negative test", "refused": "refused test"}[a.mode]
        if a.confirm is not None:
            given = a.confirm.strip()
            print(f'confirmation given via --confirm: "{given}"')
        else:
            try:
                given = input(f'Type "{phrase}" to continue: ').strip()
            except EOFError:
                sys.exit(f'no interactive input available — re-run with --confirm "{phrase}"')
        if given != phrase:
            sys.exit(f'aborted: confirmation phrase must be exactly "{phrase}"')
        io = Live(a.wait, raw=a.raw)
    else:
        log("DRY RUN — nothing is sent to the device")
        io = Dry()

    try:
        ok = {
            "negative": lambda: run_negative(io),
            "refused": lambda: run_refused(io),
            "full": lambda: run_full(io, img, a.region, a.chunk, a.sync_every),
        }[a.mode]()
        if ok and a.power_off:
            io.send("Command 8 (power off)", pkt(APP, PID_CMD, struct.pack("<H", CMD_POWER_OFF)), True)
    finally:
        if a.live:
            io.close()
        if not a.live:
            log(f"dry run: {io.sent} packets, {io.bytes} bytes would be sent")
        ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        pathlib.Path(a.out).mkdir(parents=True, exist_ok=True)
        path = pathlib.Path(a.out) / f"flash_{a.mode}_{'live' if a.live else 'dry'}_{ts}.log"
        path.write_text("\n".join(LOG) + "\n")
        print(f"log saved -> {path}")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
