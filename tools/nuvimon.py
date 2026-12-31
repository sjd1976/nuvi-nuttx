#!/usr/bin/env python3
"""nuvimon — host side of the bare-metal USB debug monitors.
nuvi 52 monitor = USB 1209:0001 (RAM window 0x10800000-0x117fffff), nuvi 1390 m5 monitor =
USB 1209:0002 (RAM window 0x01000000-0x03dfffff), nuvi 350 p1 = USB 1209:0004 (RAM window
0x10100000-0x11efffff). --device 52|1390|350|auto (default auto, or NUVIMON_DEVICE)
picks the profile by USB PID. Commands on bulk OUT 0x01, replies, heartbeats and program output on bulk IN 0x81.

  nuvimon.py version
  nuvimon.py peek 0x80130020 [0x80130024 ...]
  nuvimon.py dump 0x11d40000 256 [--width 1|2|4]
  nuvimon.py watch 0x8002a068 0x80130000 [--interval 0.25] [--count 40]
  nuvimon.py heartbeat [--seconds 10]
  nuvimon.py touch [--interval 0.25] [--count 40]   (52: raw X/Y/Z1/Z2 + pen-down)
  nuvimon.py irq [--count 40] [--interval 0.25]     (52: interrupt statistics)
  nuvimon.py run prog.bin [--addr RAMWIN_START] [--seconds 10] [--send LINE --send-after 5]
                                             upload to RAM, verify CRC, execute, show output
  nuvimon.py reboot                          (1390: SP805 watchdog reset - NEVER after NuttX
                                              has run, the unit then stays dark until the power key)
  nuvimon.py console                         interactive terminal to a program's USB console
                                             (e.g. NuttX nsh); Ctrl-] quits
  nuvimon.py nsh "command" [--seconds 10]    send one line to the console and print what comes back

Writes only through 'run' (RAM window only). The 52 monitor refuses the MUSB window
0x80100000-0x801000ff; data aborts on unmapped addresses are caught (status 5), but reads in
0x20000000-0x7fffffff hang the 52's bus and are refused (--force overrides). Addresses outside known-good
regions need --force."""
import argparse, os, struct, sys, time
import usb.core, usb.util
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import usbshare                                  # asks the internet service (usbnet_service.py) for the cable

VID, PID, EP_OUT, EP_IN = 0x1209, 0x0001, 0x01, 0x81
KNOWN = [  # (lo, hi, what) — regions the loader / stock firmware are known to access
    (0x10000000, 0x12000000, "RAM (32 MB, inferred)"),
    (0x80001000, 0x80003000, "clock/power ctl"), (0x80003000, 0x80004000, "reset/'WDT-like'"),
    (0x80022000, 0x80023000, "interrupt controller"), (0x8002a000, 0x8002b000, "timer"),
    (0x8002c000, 0x8002d000, "RTC/power"), (0x80034000, 0x80035000, "?"),
    (0x80060000, 0x80062000, "PMU/analog + GPIO?"), (0x80100100, 0x80101000, "USB PHY/extras"),
    (0x80130000, 0x80131000, "LCD controller"),
]
# Device profiles: --device 52|1390|350|auto (or NUVIMON_DEVICE=...; default auto-detects USB PID).
DEVICE = os.environ.get("NUVIMON_DEVICE", "auto")
RAMWIN = (0x10800000, 0x11800000)
TIMER_HZ = 914100
KNOWN_52 = KNOWN
KNOWN_1390 = [
    (0x00000000, 0x04000000, "RAM (64 MB)"),
    (0x10100000, 0x10160000, "SMC/MPMC/LCD/DMA/VIC/DMA2"),
    (0x101e0000, 0x101ff000, "sysctrl/WDT/timers/GPIO/RTC/I2C/UART/SD/MSP"),
    (0x10200100, 0x10201000, "USB glue/extras"),
]

KNOWN_350 = [
    (0x10000000, 0x12000000, "RAM (32 MB)"),
    (0xfffb0000, 0xfffb4000, "OMAP public peripherals / OTG"), (0xfffb4800, 0xfffc0000, "OMAP public peripherals"),
    (0xfffe0000, 0xffff0000, "OMAP private peripherals: interrupts, clocks, DMA, LCD"),
]
PIDS = {"52": 0x0001, "1390": 0x0002, "350": 0x0004}


def select_device(choice):
    global DEVICE, PID, RAMWIN, TIMER_HZ, KNOWN
    if choice == "auto":
        found = [k for k, p in PIDS.items() if usb.core.find(idVendor=VID, idProduct=p)]
        if len(found) > 1:
            sys.exit(f"nuvimon: several units are connected ({', '.join(found)}); pass --device")
        choice = found[0] if found else "52"
    DEVICE = choice
    if DEVICE == "1390":
        PID = 0x0002
        RAMWIN = (0x01000000, 0x03e00000)
        TIMER_HZ = 3250000
        KNOWN = KNOWN_1390
    elif DEVICE == "350":
        PID = 0x0004
        RAMWIN = (0x10100000, 0x11f00000)
        TIMER_HZ = 32768
        KNOWN = KNOWN_350
    elif DEVICE == "52":
        PID = 0x0001
        RAMWIN = (0x10800000, 0x11800000)
        TIMER_HZ = 914100
        KNOWN = KNOWN_52
    else:
        sys.exit(f"nuvimon: unknown device {DEVICE!r} (52, 1390, 350, or auto)")
ST = {0: "ok", 1: "refused (MUSB window)", 2: "bad alignment/width", 3: "bad length", 5: "DATA ABORT (unmapped address, caught)"}

def region(a):
    for lo, hi, w in KNOWN:
        if lo <= a < hi: return w
    return None

class Mon:
    def __init__(self, wait=10):
        usbshare.hold()
        end = time.monotonic() + wait; self.dev = None
        while time.monotonic() < end and not self.dev:
            self.dev = usb.core.find(idVendor=VID, idProduct=PID); time.sleep(0.05)
        if not self.dev: sys.exit(f"nuvimon: device {VID:04x}:{PID:04x} not found (is the monitor running and USB connected?)")
        usb.util.claim_interface(self.dev, 0); self.seq = 0
        self.drain()
    def drain(self):
        while True:
            try: self.dev.read(EP_IN, 64, timeout=50)
            except usb.core.USBTimeoutError: return
    def cmd(self, t, arg=0, addr=0, length=0):
        self.seq = (self.seq + 1) & 0xffff
        self.dev.write(EP_OUT, struct.pack("<BBHII", ord(t), arg, self.seq, addr, length), timeout=1000)
        return self.seq
    def replies(self, seq, want, timeout=2.0):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            try: p = bytes(self.dev.read(EP_IN, 64, timeout=500))
            except usb.core.USBTimeoutError: continue
            if p[:1] == b"h": continue                       # heartbeat
            if len(p) >= 4 and p[0:1] == want and struct.unpack_from("<H", p, 2)[0] == seq:
                yield p
                return_now = yield None                       # caller may continue
        return

HANG_RANGES = [(0x20000000, 0x80000000, "0x2000_0000+ (a read at 0x20900000 HUNG the CPU - no data abort)")]
def check_addrs(addrs, length, force):
    for a_ in addrs:
        for lo, hi, why in HANG_RANGES:
            if lo <= a_ < hi and not force:
                sys.exit(f"nuvimon: {a_:#010x} is in a range known to HANG the bus: {why}. --force to override.")
    for a in addrs:
        for x in (a, a + max(length, 4) - 1):
            if region(x) is None and not force:
                sys.exit(f"nuvimon: {x:#010x} is outside known-good regions; an unmapped read crashes the "
                         f"device. Re-run with --force if you are sure.")

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("op", choices=["version", "peek", "dump", "watch", "heartbeat", "touch", "irq", "run", "console", "nsh", "reboot"])
    ap.add_argument("args", nargs="*")
    ap.add_argument("--width", type=int, default=4)
    ap.add_argument("--interval", type=float, default=0.25)
    ap.add_argument("--count", type=int, default=40)
    ap.add_argument("--seconds", type=float, default=10, help="heartbeat/run/nsh: how long to listen (default 10 s)")
    ap.add_argument("--device", choices=["52", "1390", "350", "auto"], default=DEVICE, help="target model (default: auto-detect USB PID)")
    ap.add_argument("--force", action="store_true")
    ap.add_argument("--addr", type=lambda x: int(x, 0), default=None)
    ap.add_argument("--send", action="append", default=[], help="run: after --send-after s, type these lines into the console (repeatable)")
    ap.add_argument("--send-after", type=float, default=5.0)
    a = ap.parse_args()
    select_device(a.device)
    if a.addr is None:
        a.addr = RAMWIN[0]
    if a.op in ("console", "nsh"):
        return console(a)
    m = Mon()

    def peek(addr):
        s = m.cmd("P", 0, addr)
        for p in m.replies(s, b"p"):
            if p is None: break
            st = p[1]; v = struct.unpack_from("<I", p, 8)[0]
            return st, v
        return None, None

    if a.op == "version":
        s = m.cmd("V")
        for p in m.replies(s, b"v"):
            if p is None: break
            print(p[4:].decode("latin-1")); return
        sys.exit("no reply")
    if a.op == "reboot":
        s = m.cmd("R")
        for p in m.replies(s, b"r", timeout=5.0):
            if p is None: break
            if p[1] == 0: print("reboot: watchdog armed, device should reset now"); continue
            sys.exit(f"reboot: no reset (status {p[1]}, wdt value {struct.unpack_from('<I', p, 4)[0]:#x})")
        return
    if a.op == "heartbeat":
        end = time.monotonic() + a.seconds
        while time.monotonic() < end:
            try: p = bytes(m.dev.read(EP_IN, 64, timeout=500))
            except usb.core.USBTimeoutError: continue
            if p[:1] == b"h":
                n, t = struct.unpack_from("<HI", p, 2); print(f"heartbeat n={n} timer={t:#010x} ({t/TIMER_HZ:.2f} s)")
        return
    if a.op == "run":
        import zlib, pathlib
        if not a.args: sys.exit("run prog.bin")
        img = pathlib.Path(a.args[0]).read_bytes()
        base = a.addr
        if not (RAMWIN[0] <= base and base + len(img) <= RAMWIN[1]): sys.exit("image does not fit the RAM window")
        t0 = time.monotonic()
        s_ = m.cmd("V"); ver = ""
        for p in m.replies(s_, b"v"):
            if p is None: break
            ver = p[4:].decode("latin-1"); break
        if "stream L" in ver:                         # 1390 m4b+: one 'L' command, then raw 64-byte packets
            s_ = m.cmd("L", 0, base, len(img)); ready = False
            for p in m.replies(s_, b"l"):
                if p is None: break
                if p[1] != 0: sys.exit(f"L refused: status {p[1]}")
                ready = True; break
            if not ready: sys.exit("no reply to L")
            m.dev.write(EP_OUT, img, timeout=10000 + len(img) // 50)
            for p in m.replies(s_, b"l", timeout=5.0 + len(img) / 1e6):          # the monitor CRCs it first
                if p is None: break
                if p[1] != 0x80: sys.exit(f"L failed: status {p[1]}, got {struct.unpack_from('<I', p, 4)[0]} bytes")
                break
            else:
                sys.exit("no completion for L")
        for off in (range(0, len(img), 52) if "stream L" not in ver else ()):
            chunk = img[off:off + 52]
            m.seq = (m.seq + 1) & 0xffff
            m.dev.write(EP_OUT, struct.pack("<BBHII", ord("W"), 0, m.seq, base + off, len(chunk)) + chunk, timeout=1000)
            ok = False
            for p in m.replies(m.seq, b"w"):
                if p is None: break
                if p[1] != 0: sys.exit(f"W failed at {base+off:#x}: status {p[1]}")
                ok = True; break
            if not ok: sys.exit(f"no reply to W at {base+off:#x}")
        s_ = m.cmd("C", 0, base, len(img)); crc = None
        for p in m.replies(s_, b"c", timeout=2.0 + len(img) / 1e6):          # ~0.3 s per MB
            if p is None: break
            crc = struct.unpack_from("<I", p, 8)[0]; break
        if crc is None: sys.exit("no reply to C - not executing")
        want = zlib.crc32(img) & 0xffffffff
        print(f"uploaded {len(img)} bytes to {base:#x} in {time.monotonic()-t0:.2f}s; crc device {crc:#010x} file {want:#010x}", flush=True)
        if crc != want: sys.exit("CRC MISMATCH - not executing")
        s_ = m.cmd("X", 0, base)
        end = time.monotonic() + a.seconds; started = False; t_start = time.monotonic()
        to_send = list(a.send); next_send = t_start + a.send_after
        while time.monotonic() < end:
            if to_send and m.dev is not None and time.monotonic() >= next_send:
                line = to_send.pop(0)
                print(f"\n--- sending {line!r} at +{time.monotonic()-t_start:.1f}s", flush=True)
                try: m.dev.write(EP_OUT, (line + "\n").encode(), timeout=1000)
                except usb.core.USBError as e: print(f"--- send failed: {e}", flush=True)
                next_send = time.monotonic() + 3.0
            try: p = bytes(m.dev.read(EP_IN, 64, timeout=500))
            except usb.core.USBTimeoutError: continue
            except usb.core.USBError as e:
                # Device re-enumerated (e.g. a RAM program like NuttX handles USB itself): reconnect.
                print(f"\n--- USB {e.__class__.__name__} at +{time.monotonic()-t_start:.1f}s ({e}); reconnecting...", flush=True)
                try: usb.util.dispose_resources(m.dev)
                except Exception: pass
                m.dev = None
                while time.monotonic() < end and m.dev is None:
                    time.sleep(0.2)
                    d = usb.core.find(idVendor=VID, idProduct=PID)
                    if d:
                        try: usb.util.claim_interface(d, 0); m.dev = d
                        except usb.core.USBError: pass
                if m.dev: print(f"--- reconnected at +{time.monotonic()-t_start:.1f}s", flush=True)
                continue
            if p[:1] == b"o": print(p[4:].decode("latin-1"), end="", flush=True)
            elif p[:1] == b"x" and struct.unpack_from("<H", p, 2)[0] == s_:
                if p[1] == 0 and not started: started = True; print(f"--- running at {base:#x}", flush=True)
                elif p[1] == 0x80: print(f"--- returned {struct.unpack_from('<I', p, 4)[0]:#x}"); return
                elif p[1] == 6: sys.exit("X refused (outside RAM window / already running)")
        print("--- no return within timeout (program still running or hung)")
        return
    if a.op == "irq":
        prev = None
        for i in range(a.count):
            s_ = m.cmd("I")
            for p in m.replies(s_, b"i"):
                if p is None: break
                nf = (len(p) - 4) // 4
                f = struct.unpack_from(f"<{nf}I", p, 4)
                names = ["itcm", "dtcm", "vectors_ok", "irqs", "sof", "spurious", "other", "last_irq", "cirq+0x10", "cirq+0x14", "itcm_bank1", "tcm_sel", "storm", "ticks", "other_n"]
                d = dict(zip(names, f))
                rate = "" if prev is None else (f"   (+{d['irqs']-prev['irqs']} irqs, +{d['sof']-prev['sof']} sof" + (f", +{d['ticks']-prev['ticks']} ticks" if 'ticks' in d else "") + " since last)")
                print(f"itcm={d['itcm']:#010x} dtcm={d['dtcm']:#010x} vectors_ok={d['vectors_ok']} irqs={d['irqs']} sof={d['sof']} "
                      f"spurious={d['spurious']} other={d['other']} last={d['last_irq']} cirq+10={d['cirq+0x10']:#x} cirq+14={d['cirq+0x14']:#x}"
                      + (f" itcm_bank1={d['itcm_bank1']:#010x} tcm_sel={d['tcm_sel']}" if 'tcm_sel' in d else "")
                      + (f" STORM={d['storm']}" if 'storm' in d else "")
                      + (f" TICKS={d['ticks']} other_irq_no={d['other_n']}" if 'ticks' in d else "") + rate, flush=True)
                prev = d; break
            else:
                print("(no reply)")
            time.sleep(a.interval)
        return
    if a.op == "touch":
        print("   #  pen  tsctl        x      y     z1     z2   timeouts  61420      61428")
        for i in range(a.count):
            s_ = m.cmd("T")
            for p in m.replies(s_, b"t"):
                if p is None: break
                tsctl = struct.unpack_from("<I", p, 4)[0]
                x, y, z1, z2 = struct.unpack_from("<4H", p, 8); to = p[16]
                v1, v2 = struct.unpack_from("<II", p, 20)
                pen = "DOWN" if tsctl & 2 else "up  "
                print(f"{i:4d}  {pen} {tsctl:#06x}  {x:5d}  {y:5d}  {z1:5d}  {z2:5d}   {to:#04x}   {v1:#010x} {v2:#010x}", flush=True)
                break
            else:
                print(f"{i:4d}  (no reply)", flush=True)
            time.sleep(a.interval)
        return
    addrs = [int(x, 0) for x in a.args]
    if a.op == "peek":
        check_addrs(addrs, 4, a.force)
        for ad in addrs:
            st, v = peek(ad)
            print(f"{ad:#010x}: " + (f"{v:#010x}" if st == 0 else f"ERROR {ST.get(st, st)}") + f"   [{region(ad) or 'unknown'}]")
        return
    if a.op == "watch":
        check_addrs(addrs, 4, a.force)
        print("      " + "  ".join(f"{x:#010x}" for x in addrs))
        prev = None
        for i in range(a.count):
            vals = [peek(x)[1] for x in addrs]
            mark = "" if prev is None else "  " + " ".join("^" if v != p else " " for v, p in zip(vals, prev))
            print(f"{i:4d}  " + "  ".join(f"{v:#010x}" if v is not None else "   ----   " for v in vals) + mark)
            prev = vals; time.sleep(a.interval)
        return
    if a.op == "dump":
        if len(addrs) != 2: sys.exit("dump ADDR LEN")
        addr, length = addrs; check_addrs([addr], length, a.force)
        s = m.cmd("D", a.width, addr, length); data = b""
        for p in m.replies(s, b"d", timeout=5.0):
            if p is None:
                if len(data) >= length: break
                continue
            if p[1] != 0: sys.exit(f"ERROR {ST.get(p[1], p[1])}")
            data += p[8:]
            if len(data) >= length: break
        for o in range(0, len(data), 16):
            chunk = data[o:o + 16]
            print(f"{addr + o:#010x}: " + " ".join(f"{b:02x}" for b in chunk).ljust(48) + " " +
                  "".join(chr(b) if 32 <= b < 127 else "." for b in chunk))
        if len(data) < length: print(f"(short: got {len(data)} of {length} bytes)")

def console(a):
    """Talk to a RAM program that owns the USB console (NuttX): raw bytes out on EP1 OUT,
    'o' packets in on EP1 IN. No monitor command protocol is used here."""
    usbshare.hold()
    dev = None
    end = time.monotonic() + 10
    while time.monotonic() < end and not dev:
        dev = usb.core.find(idVendor=VID, idProduct=PID); time.sleep(0.05)
    if not dev: sys.exit(f"nuvimon: device {VID:04x}:{PID:04x} not found")
    usb.util.claim_interface(dev, 0)
    def pump(timeout_ms):
        try: buf = bytes(dev.read(EP_IN, 64 * 64, timeout=timeout_ms))
        except usb.core.USBTimeoutError: return b""
        out = b""
        for i in range(0, len(buf), 64):
            pk = buf[i:i + 64]
            if pk[:1] == b"o": out += pk[4:]
        return out
    if a.op == "nsh":
        cmdline = (" ".join(a.args) + "\n").encode()
        pump(50)
        for i in range(0, len(cmdline), 64):
            dev.write(EP_OUT, cmdline[i:i + 64], timeout=1000)
        end = time.monotonic() + a.seconds; out = b""
        while time.monotonic() < end:
            out += pump(200)
        sys.stdout.write(out.decode("latin-1")); sys.stdout.flush()
        return
    import termios, tty, select, os
    fd = sys.stdin.fileno(); old = termios.tcgetattr(fd)
    print("nuvimon console - Ctrl-] to quit", flush=True)
    try:
        tty.setraw(fd)
        while True:
            r, _, _ = select.select([fd], [], [], 0.02)
            if r:
                ch = os.read(fd, 64)
                if b"\x1d" in ch: break
                dev.write(EP_OUT, ch.replace(b"\r", b"\n"), timeout=1000)
            data = pump(10)
            if data:
                os.write(sys.stdout.fileno(), data.replace(b"\n", b"\r\n"))
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old); print()

if __name__ == "__main__":
    main()
