#!/usr/bin/env python3
"""Runs the real 52 monitor binary (with a dummy NuttX) and the slot writer in an ARM1136 emulator with small models of
the timer, eMMC controller, touch, power key and USB.  Needs `pip install unicorn`.
  emu52.py STOCK.bin [OUTDIR]      STOCK = fw_all.bin of 4.00; OUTDIR gets the menu screens as .rgb565
Not shown: real timing, the real panel, and whether the original firmware likes the real hardware state."""
import os, struct, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from unicorn import *
from unicorn.arm_const import *

HERE = os.path.dirname(os.path.abspath(__file__)); R = os.path.join(HERE, "../..")
sys.path.insert(0, HERE)
import mkslot52
mk = mkslot52.mk
rd = lambda p: open(p, "rb").read()
HZ, LOAD, OS = 914062, 0x10032000, 0x10800000
REG = [getattr(sys.modules[__name__], f"UC_ARM_REG_R{i}") for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR]
LOADER = {9: 0, 10: 0, 11: 0x22, 12: 1, 14: 0x10016F3B}
CAL = (40173, -78, -5332323, -139, 35509, -9665888)
L = mk.layout(); S0 = L["SLOT_FIRST"]


def panel(x, y):
    a, b, c, d, e, f = CAL; X, Y, det = x * 65536 - c, y * 65536 - f, a * e - b * d
    return round((X * e - b * Y) / det), round((a * Y - d * X) / det)


def taps(*t):
    return lambda now: next((panel(x, y) for a, x, y in t if a <= now < a + .3), None)


class Unit:
    def __init__(s, image, flash=None, touch=None, key=None, usb=(), regs=LOADER, sd="ok", stay=False):
        s.t = 0; s.tick = 24; s.fast = 1 << 62; s.flash = flash or {}; s.touch = touch or (lambda t: None); s.key = key or (lambda t: False)
        s.sd = sd; s.o = {0x8002E000: 0x45620161}; s.idx = 0; s.cmds = set(); s.written = set(); s.reads = []
        s.setup = [bytes((0, 9, 1, 0, 0, 0, 0, 0))] if usb else []; s.usb = list(usb); s.fifo = b""; s.tx = b""; s.sent = []
        s.data = b""; s.w = None; s.wb = b""; s.reset = False; s.usbw = {}; s.nread = 0; s.err = 0
        u = s.u = Uc(UC_ARCH_ARM, UC_MODE_ARM); u.ctl_set_cpu_model(UC_CPU_ARM_1136)
        u.mem_map(0x10000000, 0x2000000); u.mem_map(0, 0x10000); u.mmio_map(0x80000000, 0x200000, s.mr, None, s.mw, None)
        u.mem_write(LOAD, image); u.reg_write(UC_ARM_REG_CPSR, 0xDF)
        if stay: u.mem_write(0x11EF0000, struct.pack("<2I", 0x53544159, 0x53544159 ^ 0xFFFFFFFF))
        for r, v in regs.items(): u.reg_write(REG[r], v)
        u.hook_add(UC_HOOK_MEM_INVALID, s.bad); u.hook_add(UC_HOOK_INSN_INVALID, s.tcm)
    def bad(s, u, acc, a, n, v, d): s.stop = f"bad access {a:#x} pc {u.reg_read(UC_ARM_REG_PC):#x}"; return False
    def tcm(s, u, d):                              # the emulator has no TCM registers: read as 0 (monitor runs polled)
        pc = u.reg_read(UC_ARM_REG_PC); i = struct.unpack("<I", u.mem_read(pc, 4))[0]
        if i & 0x0F0F0F10 != 0x0E090F10: return False
        if i >> 20 & 1: u.reg_write(REG[i >> 12 & 15], 0)
        u.reg_write(UC_ARM_REG_PC, pc + 4); return True
    def sec(s): return s.t / HZ

    def mr(s, u, o, n, d):
        a = 0x80000000 + o
        if a == 0x8002A068:
            s.t += s.tick if s.t < s.fast else 1500
            if s.t > s.limit: s.stop = "time"; u.emu_stop()
            return s.t & 0xFFFFFFFF
        if a == 0x80061420: return 0 if s.key(s.sec()) else 1
        if a == 0x80034040: return 2 if s.touch(s.sec()) else 0
        if a == 0x80034044:
            p = s.touch(s.sec()) or (0, 0); return p[0] if s.o.get(0x8003403C, 0) >> 4 == 5 else p[1]
        if 0x80002400 <= a < 0x80002440: return 0xFFFFFFFF
        if 0x80100000 <= a < 0x80100100: return s.usb_r(a & 0xFF)
        if a == 0x8002E004: return (0 if s.data else 2) | 0
        if a == 0x8002E00C: v = struct.unpack_from("<I", s.data)[0]; s.data = s.data[4:]; return v
        if a == 0x8002E02C: return 0
        if a == 0x8002E030: return 4 << 9 | 0x100
        if a == 0x8002E040: return 2 if s.sd == "dead" else 1
        if a == 0x8002E044: return 4 if s.err else 1
        return s.o.get(a, 0)
    def mw(s, u, o, n, v, d):
        a = 0x80000000 + o
        if 0x80100000 <= a < 0x80100100: return s.usb_w(a & 0xFF, v)
        if a == 0x8002E000 and v & 8: s.reset = True
        if a == 0x8002E00C and s.w is not None:
            s.wb += struct.pack("<I", v)
            if len(s.wb) == 512: s.flash[s.w] = s.wb; s.written.add(s.w); s.w = None
        if a == 0x8002E024:
            c = v & 63; arg = s.o.get(0x8002E028, 0); s.cmds.add(c); s.err = 0
            if c == 17:
                s.nread += 1; s.reads.append(arg); s.data = s.flash.get(arg, b"\xff" * 512); s.reset = False
                s.err = s.sd == "fail" or s.sd == "flaky" and s.nread % 5 == 0
            if c == 24: assert s.reset, "write without controller reset"; s.w = arg; s.wb = b""
        s.o[a] = v
    def usb_r(s, r):
        if r == 0x0E: return s.idx
        if s.idx == 0:
            if r == 0x12: return 1 if s.setup else 0
            if r == 0x18: return 8
            if r == 0x20:
                b = s.setup[0][:1] if s.setup else b""
                if s.setup: s.setup[0] = s.setup[0][1:] or b"\0"
                return b[0] if b else 0
        if s.idx == 1:
            rdy = s.usb and s.sec() >= s.usb[0][0] and not s.setup
            if r == 0x16: return 1 if rdy else 0
            if r == 0x18: return len(s.usb[0][1]) if rdy else 0
            if r == 0x24:
                if not s.fifo: s.fifo = s.usb[0][1]
                b = s.fifo[0]; s.fifo = s.fifo[1:]; return b
        return s.usbw.get(r, 0) if r == 1 else 0
    def usb_w(s, r, v):
        if r == 0x0E: s.idx = v
        elif r == 0x12 and s.idx == 0 and v & 0x40: s.setup = s.setup[1:]
        elif r == 0x16 and s.idx == 1 and not v & 1 and s.usb and not s.setup and s.sec() >= s.usb[0][0]: s.usb.pop(0); s.fifo = b""
        elif r == 0x24: s.tx += bytes((v & 255,))
        elif r == 0x12 and s.idx == 1 and v & 1: s.sent.append(s.tx); s.tx = b""
        else: s.usbw[r] = v

    def run(s, watch, seconds, start=LOAD, count=0):
        s.limit = s.t + int(seconds * HZ); s.stop = None; s.first = start
        hs = [s.u.hook_add(UC_HOOK_CODE, s.hit, n, a, a) for a, n in watch.items()]
        try: s.u.emu_start(start, 0xFFFFFFF0, count=count)
        except UcError as e: s.stop = s.stop or f"{e} pc {s.u.reg_read(UC_ARM_REG_PC):#x}"
        for h in hs: s.u.hook_del(h)
        return s.stop or "count"
    def hit(s, u, a, n, name):
        if s.first == a: s.first = None; return
        s.stop = name; u.emu_stop()
    def reg(s, i): return s.u.reg_read(REG[i])


ENDS = {OS: "nuttx", LOAD: "stock", 0x10000200: "loader"}


def main():
    stock = rd(sys.argv[1]); out = sys.argv[2] if len(sys.argv) > 2 else None
    tmp = tempfile.mkdtemp(); pay = os.path.join(tmp, "os.bin"); open(pay, "wb").write(struct.pack("<I", 0xE12FFF1E) * 2000)
    for f in ("nuvi52/monitor", "common"):
        subprocess.run(["mkdir", "-p", f"{tmp}/{f}"]); subprocess.run(f"cp {R}/baremetal/{f}/*.[chSl]* {R}/baremetal/{f}/Makefile {tmp}/{f}/ 2>/dev/null", shell=True)
    subprocess.run(["make", "-s", "-C", f"{tmp}/nuvi52/monitor", "-B", "usbdebug.bin", f"OS={pay}"], check=True, stdout=subprocess.DEVNULL)
    IMG = rd(f"{tmp}/nuvi52/monitor/usbdebug.bin"); mkslot52.image_copy_len(IMG)            # the loader accepts it
    slot = mk.build(stock, "4.00")
    good = {S0 + i // 512: slot[i:i + 512] for i in range(0, len(slot), 512)}; good[L["REGION_FIRST"]] = IMG[:512]
    empty = {L["REGION_FIRST"]: IMG[:512]}
    LDS = set(range(0x100, 0x100 + 349))
    n = len(slot) // 512; mine = set(range(S0, S0 + n))
    OPEN = (2, 30, 60); GAR = (OPEN, (24, 350, 120), (25, 120, 120))

    def shot(u, name):
        if out: open(f"{out}/{name}.rgb565", "wb").write(bytes(u.u.mem_read(0x11D40000, 480 * 272 * 2)))
    def handoff(u):
        k = mkslot52.image_copy_len(stock); want = bytearray(stock[:k]); struct.pack_into("<I", want, 0x46110, 0x1592348)
        assert bytes(u.u.mem_read(LOAD, k)) == bytes(want), "image not in place"
        assert [u.reg(i) for i in (9, 10, 11, 12)] == [LOADER[i] for i in (9, 10, 11, 12)], "boot arguments"
        assert u.u.reg_read(UC_ARM_REG_CPSR) & 0xDF == 0xDF and u.usbw.get(1) == 0 and u.o[0x80022048] == u.o[0x8002204C] == 0xFFFFFFFF
    def boot(name, want, secs=12, check=None, **k):
        def job():
            u = Unit(IMG, **k); u.fast = 27 * HZ; r = u.run(ENDS, secs)      # all inputs come in the first 27 s
            assert u.cmds <= {13, 17} and set(u.reads) <= mine | (LDS if "loader" in name else set()), (name, u.cmds)
            assert r == want, f"{name}: {r} at {u.sec():.1f} s, wanted {want}"
            if check: assert check(u) is not False, f"{name}: {r} at {u.sec():.1f} s"
            return f"ok   {name}: {r} at {u.sec():.2f} s"
        jobs.append(job)
    jobs = []
    boot("no input", "nuttx", check=lambda u: 4.9 < u.sec() < 6 and not u.cmds)
    boot("touch stuck from power-on", "nuttx", touch=lambda t: (500, 400), check=lambda u: u.sec() < 6)
    boot("0xf5 packets do not stop autoboot", "nuttx", usb=[(1.5 + i / 20, bytes((0xF5,)) + bytes(63)) for i in range(20)], check=lambda u: u.sec() < 6 and not u.usb)
    boot("PC command keeps the monitor", "time", 40, usb=[(2, struct.pack("<BBHII", ord("V"), 0, 7, 0, 0))], check=lambda u: any(b"v13" in p for p in u.sent))
    boot("reboot bootloader keeps the monitor", "time", 40, stay=True)
    boot("power key held = monitor", "time", 30, key=lambda t: .5 < t < 5)
    boot("menu, Garmin", "stock", 40, handoff, flash=dict(good), touch=taps(*GAR))
    boot("menu, Garmin, reads fail now and then", "stock", 60, handoff, flash=dict(good), sd="flaky", touch=taps(OPEN, (26, 350, 120), (26.7, 120, 120)))
    boot("power key: menu, Garmin", "stock", 40, handoff, flash=dict(good), key=lambda t: 2 < t < 2.2 or 24 < t < 24.2 or 25 < t < 27)
    boot("Garmin, answered NO, NuttX", "nuttx", 40, flash=dict(good), touch=taps(OPEN, (24, 350, 120), (25, 350, 120), (26, 120, 120)))
    boot("menu, monitor, no PC: NuttX after 3 min", "nuttx", 230, flash=dict(good), touch=taps(OPEN, (5, 120, 205)), check=lambda u: u.sec() > 180)
    boot("menu left alone", "nuttx", 320, flash=dict(good), touch=taps(OPEN), check=lambda u: u.sec() > 300)
    boot("no copy: Garmin cannot be chosen", "nuttx", 340, flash=dict(empty), touch=taps(*GAR[:2]))
    b = dict(good); b[S0 + 50] = bytes(512); boot("damaged copy", "nuttx", 340, flash=b, touch=taps(*GAR[:2]))
    b = dict(good); b[S0 + 19000] = bytes(512); boot("damaged resources", "nuttx", 340, flash=b, touch=taps(*GAR[:2]))
    boot("reads fail", "nuttx", 340, flash=dict(good), sd="fail", touch=taps(*GAR[:2]))
    boot("card dead", "nuttx", 340, flash=dict(good), sd="dead", touch=taps(*GAR[:2]))
    boot("reason 11 is never passed on", "nuttx", 340, flash=dict(good), regs={**LOADER, 12: 11}, touch=taps(*GAR[:2]))

    LDR = (OPEN, (5, 350, 205), (6, 120, 120))
    sects = lambda b: {0x100 + i // 512: b[i:i + 512] for i in range(0, 349 * 512, 512)}
    boot("factory loader: unknown version refused, NuttX follows", "nuttx", 330, flash={**empty, **sects(bytes(349 * 512))}, touch=taps(*LDR))
    boot("factory loader: reads fail", "nuttx", 330, flash=dict(empty), sd="fail", touch=taps(*LDR))
    fwa = os.environ.get("NUVI52_FWAREA")                 # backup image of the unit's firmware area
    if fwa:
        with open(fwa, "rb") as f: f.seek(0x100 * 512); real_l = f.read(349 * 512)
        def in_loader(u):
            assert bytes(u.u.mem_read(0x10000200, len(real_l))) == real_l, "loader not in place"
            assert [u.reg(i) for i in (9, 10, 11, 12)] == [0, 0, 0, 4] and u.u.reg_read(UC_ARM_REG_CPSR) & 0xDF == 0xDF
            r = u.run({}, 60, 0x10000200, count=3000000); pc = u.u.reg_read(UC_ARM_REG_PC)
            assert r in ("count", "time") and u.cmds <= {13, 17}, (r, hex(pc), u.cmds)
        boot("factory loader", "loader", 30, in_loader, flash={**empty, **sects(real_l)}, touch=taps(*LDR))

    RP = os.path.join(R, "baremetal/nuvi52/ramprog")
    def writer(name, stub, word, flash, want, res, sd="ok", bad=None):
        def job():
            u = Unit(IMG, stay=True); u.run(ENDS, 1); u.cmds = set(); u.flash = dict(flash); u.sd = sd
            img = bytearray(mk.with_stub(os.path.join(RP, stub), slot, word))
            if bad: img[bad] ^= 4
            u.u.mem_write(OS, bytes(img)); u.u.mem_write(0x11F80000, struct.pack("<I", 0xEAFFFFFE)); u.sent = []
            u.u.mem_write(0x11F80100, struct.pack("<5I", 1, *[0x11F80200] * 4)); u.u.mem_write(0x11F80200, struct.pack("<I", 0xE12FFF1E))
            u.u.reg_write(UC_ARM_REG_R0, 0x11F80100); u.u.reg_write(UC_ARM_REG_LR, 0x11F80000); u.tick = 3
            r = u.run({0x11F80000: "returned"}, 600, OS)
            assert (r, u.reg(0)) == ("returned", res), f"{name}: {r} {u.reg(0):#x}"
            assert u.written <= want and u.cmds <= ({12, 13, 17, 24} if want else {13, 17}), name
            assert set(u.reads) <= mine | {L["REGION_FIRST"]}
            if want: assert all(u.flash.get(k, b'\xff' * 512) == good[k] for k in mine) and S0 in u.written
            return f"ok   {name}: {u.reg(0):#x}, {len(u.written)} sectors written"
        jobs.append(job)
    writer("slot compare, even with the arm word: empty", "slotwrite.bin", mk.ARM, empty, set(), 0x51000100)
    writer("slot compare: same", "slotwrite.bin", 0, good, set(), 0x51000000)
    writer("armed build without the arm word", "slotwrite_armed.bin", 0, empty, set(), 0x51000100)
    writer("armed", "slotwrite_armed.bin", mk.ARM, empty, mine, 0x51000000)
    writer("armed, damaged upload", "slotwrite_armed.bin", mk.ARM, empty, set(), 0x51000002, bad=5000000)
    writer("armed, reads fail", "slotwrite_armed.bin", mk.ARM, empty, set(), 0x51000003, sd="fail")
    big = bytearray(IMG[:512]); struct.pack_into("<I", big, 16, (S0 - L["REGION_FIRST"]) * 512)
    writer("armed, our image reaches the slot", "slotwrite_armed.bin", mk.ARM, {L["REGION_FIRST"]: bytes(big)}, set(), 0x51000004)

    def real():
        u = Unit(IMG, flash=dict(good), touch=taps(*GAR)); r = u.run(ENDS, 40); assert r == "stock"; handoff(u); shot(u, "starting")
        u.tick = 3000; r = u.run({}, 60, LOAD, count=20000000)
        return f"ok   real firmware, first instructions: {r}, pc {u.u.reg_read(UC_ARM_REG_PC):#x}"
    def screens():
        for t, name in ((1, "count"), (3.5, "check"), (23, "ready"), (24.9, "confirm")):
            u = Unit(IMG, flash=dict(good), touch=taps(*GAR)); u.run(ENDS, t); shot(u, name)
        return "ok   screens"
    jobs += [real, screens]
    only = os.environ.get("EMU_ONLY")               # part of a test's name
    if only: jobs = [j for j in jobs if any(only in str(c.cell_contents) for c in j.__closure__ or () if isinstance(c.cell_contents, str))]
    me = int(os.environ.get("EMU_PART", "-1"))
    if me >= 0:
        for j in jobs[me::4]: print(j(), flush=True)
        return
    ps = [subprocess.Popen([sys.executable, *sys.argv], env={**os.environ, "EMU_PART": str(i)}) for i in range(4)]
    if any([p.wait() for p in ps]): sys.exit("FAILED")
    print("all ok")


if __name__ == "__main__":
    main()
