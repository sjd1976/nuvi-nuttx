#!/usr/bin/env python3
"""Garmin nuvi 52 preboot-loader region flasher (Linux, pyusb).

Protocol of the v4.00 preboot loader — see docs/nuvi52.md and docs/flashing_and_updates.md.
All packets: Garmin USB header <B type,3x,H id,2x,I size> + payload; app layer type = 20.

  0x4b  begin/erase   payload: u8 region          -> ALWAYS status 0x4a (u16) after the erase
  0x24  data          payload: u32 offset + bytes -> nothing on success; status 0x4a on error
  0x2d  end/flush     payload: (none)             -> nothing
  (No Acks are sent over USB — live-confirmed. Progress is confirmed with Product-Request
   sync barriers: the loader handles packets in order, so its 0xff reply proves all earlier
   packets were processed and no error status was raised.)
  cmd 8 power off     Command packet id 10, u16 8 (optional, --power-off)

Modes:
  negative  Stage 2: a single 0x24 with NO region selected and an out-of-bounds offset.
            Expected reply: status 0xb. Writes nothing (no region + bounds check).
  full      Stage 3/4: 0x4b region -> 0x24 x N -> 0x2d.

SAFETY (enforced here, not just documented):
  * Region whitelist = {0x0e}. 0x05/0x0c (boot block) and 0x4a/0x4b (boot-block staging)
    are hard-refused. The loader itself does NOT protect them.
  * Image pre-flight: 0xa55a magic, "LEND" marker, HWID 0x064d, even length, optional SHA-256.
  * Dry-run by default. --live requires typing a confirmation phrase.
  * Every packet in/out logged to captures/; abort on first unexpected status.
"""
import os
import argparse, datetime, hashlib, pathlib, struct, sys, time
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

VID, PID = 0x091E, 0x0003
EP_OUT, EP_INT, EP_BULK_IN = 0x01, 0x82, 0x83
APP = 20
PID_BEGIN, PID_DATA, PID_END, PID_STATUS, PID_ACK, PID_CMD = 0x4B, 0x24, 0x2D, 0x4A, 6, 10
CMD_POWER_OFF = 8

ALLOWED_REGIONS = {0x0E}
FORBIDDEN_REGIONS = {0x05: "Boot Block (version record)", 0x0C: "Boot Block code",
                     0x4A: "boot-block staging 'J'", 0x4B: "boot-block staging 'K'"}
HWID = 0x064D
IMAGE_BASE = 0x10032000
KNOWN_IMAGES = {
    "c48855628d3fc7264c2840064eeee0ef7844bb09112bbf8e77dfb3c3aae24c6b": "stock 4.00 fw_all.bin (region 0x0e)",
    "37209d85844bc3654c8d28915d8f7f9e25fe78839103778689a4ed4a9f4a9f1a": "MOD 4.00: main-menu 'Where To?' -> 'It works!' (9-byte string patch)",
    "f6c05bbe60b6963b870aa94091029b4a018ecb0e5f847f782e3e3999e0af4fd3": "BARE-METAL colorbars test (historical, replaces the stock firmware; 20 s countdown then power-off)",
    "662da961493848c61b01874cf269e00c48189b4390876b22a3350e852c7898b0": "BARE-METAL diag (baremetal/nuvi52/diag): ARM11-safe startup, timer-step colours + binary counter + CPU heartbeat, no power-off",
    "3c5beb1539385b73fc523cbd0fe00c0cb23554090081d37b8d9719d74f8e91f8": "BARE-METAL usbdebug v1: polled MUSB FS device 1209:0001, text on EP 0x81",
    "6f6945c9328a2f48fe80d88ead3d4caa7853a054daed2baf213d20dd70f16e9f": "BARE-METAL usbdebug v2: read-only USB monitor (peek/dump), EP 0x81 IN + 0x01 OUT",
    "5b7e2c1e768a9f6e979555ab397daa039b3b9f033b65162f96b6fa9023a590c2": "BARE-METAL usbdebug v3: monitor + T touch sample (writes only 0x8003403c, 0x80034040 bit0)",
    "40a3d3b080b64a8b4cb297c9cd74539c91719c8a60bb40cf00930e44e906e4a1": "BARE-METAL usbdebug v4: + IRQ test (vectors @0x0 after ITCM check, MUSB SOF IRQ 8), abort-safe peek, I cmd",
    "88cbd9bcdb11bda546f33c089d0effeb0ef89bc6aa2569dc72a2c502d5f64562": "BARE-METAL usbdebug v5: v4 + TCM bank-0 check fix",
    "b6fc870b9c694314a57fd689115ef9718afb7665aa9637523421ae6859361e9d": "BARE-METAL usbdebug v6: v5 + IRQ storm guard + on-screen IRQ diagnostics",
    "96fe7ba33338ed7123db975e042a5c7ffe9b2e39a4113482fc83974bda78e75d": "BARE-METAL usbdebug v7: disable-all, IRQ 39 timer (acked) + IRQ 8 SOF",
    "834966d40a407d940a1a2726ff903e463568b91ad585a7c1f336da746a68519d": "BARE-METAL usbdebug v8: IRQ handler captures INTRUSB/INTRTX/INTRRX",
    "555a55440b41993e2d075d15a0b204000170eef61173aafeb727ebcebb022f7e": "BARE-METAL usbdebug v9: resident monitor + RAM loader (W/C/X limited to 0x10800000-0x117fffff)",
}
STATUS_TEXT = {0: "OK", 2: "erase size mismatch", 3: "short write", 0xB: "unknown region / out of bounds"}
NEG_OFFSET = 0xFFFFFFF0
# Regions whose 0x4b the loader REFUSES (per-region flag in the loader): reply Ack + status 1,
# no erase.
LOADER_REFUSED_REGIONS = {0x0D, 0x29, 0x5E, 0x5F, 0x22}
REFUSED_TEST_REGION = 0x5F   # even, beyond any region -> driver bounds check fails before writing

LOG = []
def log(msg):
    line = f"{time.monotonic():10.3f}  {msg}"
    print(line, flush=True); LOG.append(line)

def pkt(ptype, pid, data=b""):
    return struct.pack("<B3xH2xI", ptype, pid, len(data)) + data

def parse(buf):
    out, off = [], 0
    while off + 12 <= len(buf):
        t, i, n = struct.unpack_from("<B3xH2xI", buf, off)
        out.append((t, i, bytes(buf[off + 12: off + 12 + n]))); off += 12 + n
    return out

def short(p, n=16):
    return p[:12 + n].hex() + ("…" if len(p) > 12 + n else "")

# ---------------------------------------------------------------- pre-flight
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
    if len(img) % 2: problems.append("odd length (loader read-modify-writes odd bytes; refuse)")
    try:
        p4 = u32(4) - IMAGE_BASE
        if not (0 <= p4 < len(img) - 1) or u16(p4) != 0xA55A: problems.append("magic 0xa55a at [+4] pointer missing")
        L = u32(0x10)
        if not (0 < L <= len(img) - 4) or u32(L) != 0x444E454C: problems.append("'LEND' marker at [+0x10] length missing")
        p8 = u32(8) - IMAGE_BASE
        if not (0 <= p8 < L) or u16(p8) != HWID: problems.append(f"HWID {HWID:#06x} at [+8] pointer missing")
        else: log(f"header OK: 0xa55a @+{p4:#x}, L={L:#x} 'LEND', HWID {HWID} @+{p8:#x}")
    except struct.error:
        problems.append("image too short for header")
    if expect_sha and sha != expect_sha.lower(): problems.append(f"sha256 != expected {expect_sha}")
    if problems:
        sys.exit("PRE-FLIGHT FAILED:\n  - " + "\n  - ".join(problems))
    return sha

# ---------------------------------------------------------------- transport
class Dry:
    """Records packets instead of sending; fakes OK replies so the sequence can be reviewed."""
    live = False
    def __init__(self): self.sent = 0; self.bytes = 0
    def send(self, name, p, verbose):
        self.sent += 1; self.bytes += len(p)
        if verbose: log(f"DRY OUT {name}: {short(p)}")
    def wait_reply(self, *a, **k): return 0
    def sync(self, label, *a, **k):
        self.send(f"sync ({label}): Product Request", pkt(APP, 0xFE), False); return 0
    def product_id(self):
        self.send("identity check: Product Request", pkt(APP, 0xFE), True); return HWID, 0

class Live:
    live = True
    def __init__(self, wait, raw=False):
        self.raw = raw
        import usb.core, usb.util
        self.usb, self.util = usb, usb.util
        log(f"waiting up to {wait:.0f}s for {VID:04x}:{PID:04x} (hold the upper-left corner!) ...")
        end = time.monotonic() + wait; self.dev = None
        while time.monotonic() < end and not self.dev:
            self.dev = usb.core.find(idVendor=VID, idProduct=PID); time.sleep(0.01)
        if not self.dev: sys.exit("device not seen")
        if self.dev.is_kernel_driver_active(0): self.dev.detach_kernel_driver(0)
        self.util.claim_interface(self.dev, 0)
        log(f"claimed bus {self.dev.bus} addr {self.dev.address}")
        self.pending = []
    def send(self, name, p, verbose):
        if verbose: log(f"OUT {name}: {short(p)}")
        self.dev.write(EP_OUT, p, timeout=2000)
    def read_packets(self, timeout_s):
        """Return the next packet. One USB transfer can carry several Garmin packets, so
        everything parsed is queued (earlier version dropped all but the first)."""
        # Speed fix (after Stage 3 ran at ~6 KiB/s): the per-endpoint read timeout used to be a
        # fixed 20 ms, i.e. ~40 ms of waiting after every data packet. Now it is bounded by the
        # caller's remaining time (min 1 ms; pyusb treats 0 as "wait forever"), and at least
        # one poll pass is always made, so a zero-timeout call is a quick non-blocking check.
        end = time.monotonic() + timeout_s
        first = True
        while True:
            if self.pending:
                return self.pending.pop(0)
            if not first and time.monotonic() >= end:
                return None
            first = False
            for ep, size in ((EP_INT, 64), (EP_BULK_IN, 4096)):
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
                        if (t, i) == (0, 2):      # Data Available notification
                            continue
                        self.pending.append((t, i, d))
                    if used != len(buf):
                        log(f"WARN ep{ep:02x}: {len(buf) - used} trailing bytes not parsed")
    def wait_reply(self, pid, after, timeout_s, verbose, need_status, status_grace=0.0):
        """Loader reply rules over USB (LIVE-confirmed 2026-11-21: the loader sends NO Acks on USB):
             0x4b: ALWAYS a status 0x4a after the erase          -> need_status=True
             0x24: nothing on success; status 0x4a on error
             0x2d: nothing
           need_status=False: take a short look for an error status and return 0 if none.
           Real progress confirmation comes from sync() barriers."""
        deadline = time.monotonic() + (timeout_s if need_status else status_grace)
        while True:
            r = self.read_packets(max(0.0, deadline - time.monotonic()))
            if r is None:
                if need_status:
                    log(f"TIMEOUT after {after}: no status"); return None
                return 0
            t, i, d = r
            if i == PID_STATUS and len(d) >= 2:
                if verbose: log(f"IN  type={t} id={i:#x} data={d.hex()}")
                return struct.unpack_from("<H", d)[0]
            if i in (0xFD, 0xFF):          # late Product Data / Protocol Array from a sync()
                continue
            log(f"IN  (unexpected) type={t} id={i:#x} data={d.hex()}")
    def sync(self, label, timeout_s=5.0):
        """Barrier: Product Request (read-only) is handled in order after all earlier packets, so
        its 0xff reply proves they were processed. Returns 0, an error status code, or None."""
        self.send(f"sync ({label}): Product Request", pkt(APP, 0xFE), False)
        deadline = time.monotonic() + timeout_s
        while True:
            r = self.read_packets(max(0.0, deadline - time.monotonic()))
            if r is None:
                log(f"SYNC TIMEOUT ({label})"); return None
            t, i, d = r
            if i == PID_STATUS and len(d) >= 2:
                code = struct.unpack_from("<H", d)[0]
                log(f"IN  status {code:#x} before sync reply ({label})"); return code
            if i == 0xFF:
                return 0
            if i == 0xFD:
                continue
            log(f"IN  (unexpected) type={t} id={i:#x} data={d.hex()}")
    def product_id(self, timeout_s=3.0):
        """Read-only Product Request -> (product_id, sw_version) from the 0xff reply, or None.
        The nuvi 1390's loader is also 091e:0003, so this is the only thing that tells them apart."""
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
        try: self.util.release_interface(self.dev, 0)
        except Exception: pass
        self.util.dispose_resources(self.dev)

def check(code, what):
    txt = STATUS_TEXT.get(code, "unknown") if code is not None else "no reply"
    return code == 0, f"{what}: status {code if code is None else hex(code)} ({txt})"

# ---------------------------------------------------------------- modes
def run_negative(io):
    io.send("Start Session", pkt(0, 5), True)
    if io.live:
        r = io.read_packets(1.0); log(f"IN  {r[0]}/{r[1]:#x} {r[2].hex()}" if r else "no session reply")
    p = pkt(APP, PID_DATA, struct.pack("<I", NEG_OFFSET) + b"\x00\x00")
    io.send(f"0x24 data, NO region selected, offset {NEG_OFFSET:#x}, 2 bytes", p, True)
    code = io.wait_reply(PID_DATA, "negative 0x24", 3.0, True, need_status=False, status_grace=0.5)
    if io.live:
        ok = code == 0xB
        log(("PASS" if ok else "UNEXPECTED") + f": status {code if code is None else hex(code)} (expected 0xb)")
        return ok
    return True

def run_refused(io):
    """Stage 2b: 0x4b on a region the loader refuses -> expect Ack(0x4b) + status 1, no erase.
    Unlike the 0x24 probe, 0x4b sets the reply channel, so this produces a visible answer."""
    r = REFUSED_TEST_REGION
    assert r in LOADER_REFUSED_REGIONS and r not in ALLOWED_REGIONS and r not in FORBIDDEN_REGIONS
    io.send("Start Session", pkt(0, 5), True)
    if io.live:
        x = io.read_packets(1.0); log(f"IN  {x[0]}/{x[1]:#x} {x[2].hex()}" if x else "no session reply")
    io.send(f"0x4b begin on LOADER-REFUSED region {r:#04x} (expect refusal, no erase)",
            pkt(APP, PID_BEGIN, bytes([r])), True)
    code = io.wait_reply(PID_BEGIN, "refused 0x4b", 10.0, True, need_status=True)
    if io.live:
        # drain anything else the loader sends within 0.5 s (late Ack? extra notification?)
        end = time.monotonic() + 0.5
        while (x := io.read_packets(max(0, end - time.monotonic()))) is not None:
            log(f"IN  (after status) type={x[0]} id={x[1]:#x} data={x[2].hex()}")
    if io.live:
        if code == 1:
            log("PASS: status 1 (refused) — packet layer, reply channel and flag check confirmed on this loader")
            return True
        if code == 0:
            log("ALARM: status 0 — loader ACCEPTED an erase of region 0x5f. Flag reading was wrong. Stop and review.")
        else:
            log(f"UNEXPECTED: status {code if code is None else hex(code)} (expected 1)")
        return False
    return True

def run_full(io, img, region, chunk, sync_every):
    io.send("Start Session", pkt(0, 5), True)
    if io.live:
        r = io.read_packets(1.0); log(f"IN  {r[0]}/{r[1]:#x} {r[2].hex()}" if r else "no session reply")
    ident = io.product_id()
    if ident is None or ident[0] != HWID:
        log(f"REFUSED before erase: connected loader reports product {ident[0] if ident else 'nothing'}, "
            f"expected {HWID} (nuvi 52). Wrong unit? Nothing was erased.")
        return False
    log(f"identity OK: product {ident[0]}, software {ident[1] / 100:.2f}")
    io.send(f"0x4b begin/erase region {region:#04x}", pkt(APP, PID_BEGIN, bytes([region])), True)
    ok, msg = check(io.wait_reply(PID_BEGIN, "0x4b", 60.0, True, need_status=True), "begin/erase"); log(msg)
    if not ok: return False
    if io.live: log(">>> erase accepted — loader is now locked in update mode; you may release the corner.")
    n = (len(img) + chunk - 1) // chunk; t0 = time.monotonic(); syncs = 0
    for k in range(n):
        off = k * chunk; data = img[off:off + chunk]
        verbose = k < 3 or k == n - 1
        io.send(f"0x24 data #{k+1}/{n} offset {off:#x} len {len(data)}", pkt(APP, PID_DATA, struct.pack("<I", off) + data), verbose)
        code = io.wait_reply(PID_DATA, f"0x24 @{off:#x}", 0, verbose, need_status=False)
        if code != 0:
            ok, msg = check(code, f"data @{off:#x}"); log("ABORT " + msg); return False
        if (k + 1) % sync_every == 0 or k == n - 1:
            code = io.sync(f"after data #{k+1}"); syncs += 1
            if code != 0:
                ok, msg = check(code, f"sync after data @{off:#x}"); log("ABORT " + msg); return False
        if io.live and (k % 2000 == 0) and k:
            rate = off / (time.monotonic() - t0) / 1024
            log(f"progress {off*100//len(img)}%  ({rate:.0f} KiB/s)")
    log(f"all {n} data packets confirmed processed ({syncs} sync barriers, no error status)")
    io.send("0x2d end/flush", pkt(APP, PID_END), True)
    code = io.wait_reply(PID_END, "0x2d", 0, True, need_status=False)
    if code == 0:
        code = io.sync("after 0x2d end/flush", timeout_s=30.0)
    ok, msg = check(code, "end/flush (flush result itself is not reported by the loader)"); log(msg)
    return ok

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mode", choices=["negative", "refused", "full"])
    ap.add_argument("image", nargs="?", help="image file (full mode)")
    ap.add_argument("--region", type=lambda s: int(s, 0), default=0x0E)
    ap.add_argument("--chunk", type=lambda s: int(s, 0), default=0x100, help="data bytes per 0x24 packet (even)")
    ap.add_argument("--expect-sha256")
    ap.add_argument("--live", action="store_true", help="actually talk to the device")
    ap.add_argument("--power-off", action="store_true", help="send Command 8 (power off) at the end")
    ap.add_argument("--confirm", help='live-mode confirmation phrase, instead of the interactive prompt '
                    '("negative test" or "write region 0x0e")')
    ap.add_argument("--wait", type=float, default=300)
    ap.add_argument("--raw", action="store_true", help="log every raw USB IN transfer")
    ap.add_argument("--sync-every", type=int, default=16, help="data packets between Product-Request sync barriers")
    ap.add_argument("--out", default=os.path.join(ROOT, 'captures'))
    a = ap.parse_args()
    if a.chunk <= 0 or a.chunk % 2 or a.chunk > 0x1000: sys.exit("--chunk must be even, 2..4096")

    img = None
    if a.mode == "full":
        if not a.image: sys.exit("full mode needs an image")
        img = pathlib.Path(a.image).read_bytes()
        sha = preflight(img, a.region, a.expect_sha256)
        log(f"plan: region {a.region:#04x}, {len(img)} B in {(len(img)+a.chunk-1)//a.chunk} x 0x24 packets of {a.chunk} B")

    if a.live:
        what = {"full": f"ERASE AND WRITE region {a.region:#04x} with {a.image}",
                "negative": "send ONE non-writing 0x24 probe (no region, out-of-bounds offset)",
                "refused": f"send ONE 0x4b for loader-refused region {REFUSED_TEST_REGION:#04x} (expect refusal)"}[a.mode]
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
        if given != phrase: sys.exit(f'aborted: confirmation phrase must be exactly "{phrase}"')
        io = Live(a.wait, raw=a.raw)
    else:
        log("DRY RUN — nothing is sent to the device")
        io = Dry()

    try:
        ok = {"negative": lambda: run_negative(io), "refused": lambda: run_refused(io),
              "full": lambda: run_full(io, img, a.region, a.chunk, a.sync_every)}[a.mode]()
        if ok and a.power_off:
            io.send("Command 8 (power off)", pkt(APP, PID_CMD, struct.pack("<H", CMD_POWER_OFF)), True)
    finally:
        if a.live: io.close()
        if not a.live:
            log(f"dry run: {io.sent} packets, {io.bytes} bytes would be sent")
        ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        pathlib.Path(a.out).mkdir(parents=True, exist_ok=True)
        path = pathlib.Path(a.out) / f"flash_{a.mode}_{'live' if a.live else 'dry'}_{ts}.log"
        path.write_text("\n".join(LOG) + "\n"); print(f"log saved -> {path}")
    sys.exit(0 if ok else 1)

if __name__ == "__main__":
    main()
