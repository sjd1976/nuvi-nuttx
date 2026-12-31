#!/usr/bin/env python3
"""Runs the real m5 monitor binary (and the RAM programs) in an ARM926 emulator with small models of the
hardware it uses: timer, moviNAND (PL180), PMIC/touch (I2C), power key, USB endpoints.  Needs `pip install unicorn`.
  emu1390.py [--stock blobs/nuvi1390/fw_02bd.bin]    with --stock also starts the real image and follows its first steps
What it cannot show: real timing, the real panel, and whether the original firmware likes the real hardware state."""
import argparse, importlib.util, os, struct, subprocess, sys, tempfile, zlib
from unicorn import *
from unicorn.arm_const import *

HERE = os.path.dirname(os.path.abspath(__file__))
R = os.path.join(HERE, "../../..")
MON, RP = os.path.join(R, "baremetal/nuvi1390/monitor"), os.path.join(R, "baremetal/nuvi1390/ramprog")
sys.path.insert(0, HERE)
import test_mkslot
mk = test_mkslot.mk
rd = lambda p: open(p, "rb").read()
HZ = 3250000
REGS = [getattr(sys.modules[__name__], f"UC_ARM_REG_R{i}") for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR]
LOADER = {0: 0x60000, 9: 0, 10: 0, 11: 0x22, 12: 1, 13: 0x012D7F20, 14: 0x000303E3}
SD_ALLOWED = {0, 1, 2, 3, 6, 7, 9, 12, 13, 16, 17, 18}


class Unit:
    """touch(t) -> raw (x, y, z) or None; key(t) -> bool; pmic: ok | dead | hang (conversion never ends)"""
    def __init__(s, image, flash=None, touch=None, key=None, pmic="ok", usb=(), regs=LOADER, mmu=True, sd="ok"):
        s.t = 0; s.tick = 120; s.flash = flash or {}; s.touch = touch or (lambda t: None); s.key = key or (lambda t: False)
        s.pmic, s.sd = pmic, sd
        s.gpio = 1 << 29; s.usbreg = {}; s.glue = s.glue0 = 0x1081; s.idx = 0
        s.setup = [bytes((0, 9, 1, 0, 0, 0, 0, 0))] if usb else []; s.usb = list(usb); s.fifo = b""; s.tx = b""; s.sent = []
        s.preg = {7: 0x30, 8: 7}; s.pw = set(); s.i2c = []; s.i2c_n = 0; s.ris = 0; s.rfr = 0
        s.cmds = set(); s.cs = 0; s.rsp = 0; s.data = b""; s.dpos = 0; s.reads = []; s.dlen = 0; s.other = {}
        s.wsect = None; s.wbuf = b""; s.written = set()
        u = s.u = Uc(UC_ARCH_ARM, UC_MODE_ARM); u.ctl_set_cpu_model(UC_CPU_ARM_926)
        u.mem_map(0, 0x4000000)
        u.mem_map(0x80000000, 0x100000); u.mem_map(0xA0000000, 0x100000)
        u.mmio_map(0x10100000, 0x200000, s.mr, None, s.mw, None)
        u.mem_write(0x60000, image)
        if mmu:                                   # the loader's identity map: MMU, D and I cache on
            u.mem_write(0x3E00000, b"".join(struct.pack("<I", i << 20 | 0xC1E) for i in range(4096)))
            u.reg_write(UC_ARM_REG_CP_REG, (15, 0, 0, 2, 0, 0, 0, 0x3E00000))
            u.reg_write(UC_ARM_REG_CP_REG, (15, 0, 0, 3, 0, 0, 0, 0xFFFFFFFF))
            u.reg_write(UC_ARM_REG_CP_REG, (15, 0, 0, 1, 0, 0, 0, 0x0005127D))     # alignment faults left off (unicorn)
        u.reg_write(UC_ARM_REG_CPSR, 0xDF)
        for r, v in regs.items(): u.reg_write(REGS[r], v)
        s.stop = None; s.stops = {}
        u.hook_add(UC_HOOK_MEM_INVALID, s.bad)

    def bad(s, u, acc, a, n, v, d):
        s.stop = f"bad access {a:#x} pc {u.reg_read(UC_ARM_REG_PC):#x}"; return False
    def sec(s): return s.t / HZ

    # ---- registers ----
    def mr(s, u, o, n, d):
        a = 0x10100000 + o
        if a == 0x101E3044:
            s.t += s.tick
            if s.t > s.limit: s.stop = "time"; u.emu_stop()
            return -s.t & 0xFFFFFFFF
        if a == 0x10120010: return 0x03F80800
        if a == 0x1012001C: return 0x000D0829
        if a == 0x101E4000: return s.gpio & ~(1 << 14) | (1 << 14 if s.key(s.sec()) else 0)
        if a == 0x10200204: return s.glue
        if 0x10200000 <= a < 0x10200100: return s.usb_r(a & 0xFF, n)
        if 0x101F8000 <= a < 0x101F8100:
            r = a & 0xFF
            return s.ris if r == 0x30 else s.rfr if r == 0x18 else 0x13 if r == 0 else 0
        if 0x101F6000 <= a < 0x101F6100:
            r = a & 0xFF
            if r == 0x34: return s.sta()
            if r == 0x14: return s.rsp
            if r == 0x80:
                v = struct.unpack_from("<I", s.data, s.dpos)[0]; s.dpos += 4; return v
            return s.other.get(a, 0)
        return s.other.get(a, 0)

    def mw(s, u, o, n, v, d):
        a = 0x10100000 + o
        if a == 0x101E4004: s.gpio |= v
        elif a == 0x101E4008: s.gpio &= ~v
        elif a == 0x10200204: s.glue = v
        elif 0x10200000 <= a < 0x10200100: s.usb_w(a & 0xFF, v)
        elif 0x101F8000 <= a < 0x101F8100: s.i2c_w(a & 0xFF, v)
        elif 0x101F6000 <= a < 0x101F6100: s.sd_w(a & 0xFF, v)
        s.other[a] = v

    # ---- MUSB: one SET_CONFIGURATION, then the packets in usb = [(time, bytes)] ----
    def usb_r(s, r, n):
        if r == 0x0E: return s.idx
        if s.idx == 0:
            if r == 0x12: return 1 if s.setup else 0
            if r == 0x18: return 8
            if r == 0x20:
                b = s.setup[0][0] if s.setup and s.setup[0] else 0
                if s.setup and s.setup[0]: s.setup[0] = s.setup[0][1:] or b"\0"
                return b
        if s.idx == 1:
            rdy = s.usb and s.sec() >= s.usb[0][0] and not s.setup
            if r == 0x16: return 1 if rdy else 0
            if r == 0x18: return len(s.usb[0][1]) if rdy else 0
            if r == 0x24:
                if not s.fifo: s.fifo = s.usb[0][1]
                b = s.fifo[0]; s.fifo = s.fifo[1:]; return b
            if r == 0x1F: return 0x99
        return s.usbreg.get(r, 0) if r in (1, 6, 8, 0xB) else 0
    def usb_w(s, r, v):
        if r == 0x0E: s.idx = v
        elif r == 0x12 and s.idx == 0 and v & 0x40: s.setup = s.setup[1:]
        elif r == 0x16 and s.idx == 1 and v == 0 and s.usb: s.usb.pop(0); s.fifo = b""
        elif r == 0x24: s.tx += bytes((v & 255,))
        elif r == 0x12 and s.idx == 1 and v & 1: s.sent.append(s.tx); s.tx = b""
        else: s.usbreg[r] = v

    # ---- PMIC ----
    def i2c_w(s, r, v):
        if r == 0x38: s.ris &= ~v
        elif r == 0x0C:
            if v & 1: s.rfr = s.pmic_r(s.preg_sel); s.done()
            else: s.i2c = []; s.i2c_n = v >> 15 & 0x7FF
        elif r == 0x10:
            s.i2c.append(v & 255)
            if len(s.i2c) == s.i2c_n:
                s.preg_sel = s.i2c[0]
                if s.i2c_n == 2 and s.pmic != "dead": s.pw.add(s.i2c[0]); s.preg[s.i2c[0]] = s.i2c[1]
                s.done()
    def done(s): s.ris |= 0 if s.pmic == "dead" else 1 << 19
    def pmic_r(s, r):
        if r == 7: return s.preg[7] if s.pmic == "hang" else s.preg[7] & ~0x40
        if r in (9, 10):
            p = s.touch(s.sec()) or (0, 0, 0)
            v = p[s.preg[8]] if s.preg[8] < 3 else 0
            return v & 255 if r == 9 else v >> 8
        return s.preg.get(r, 0)

    # ---- card (byte addressed) ----
    def sector(s, n): return s.flash.get(n, b"\xff" * 512)
    def sd_w(s, r, v):
        if r == 0x28: s.dlen = v
        if r == 0x38: s.cs &= ~v
        if r == 0x80 and s.wsect is not None:
            s.wbuf += struct.pack("<I", v)
            if len(s.wbuf) == 512: s.flash[s.wsect] = s.wbuf; s.written.add(s.wsect); s.wsect = None; s.cs |= 1 << 8
        if r != 0x0C or not v & 0x400: return
        c = v & 63; arg = s.other.get(0x101F6008, 0); s.cmds.add(c); s.cs = 0x40 if v & 0x40 else 0x80
        s.rsp = {1: 0x80FF8080}.get(c, 4 << 9 | 0x100)
        if s.sd == "dead": s.cs = 4
        s.data = b""; s.dpos = 0
        if c == 24: s.wsect = arg // 512; s.wbuf = b""
        if c in (17, 18):
            first = arg // 512; n = s.dlen // 512; s.reads.append((first, n))
            s.data = b"".join(s.sector(first + i) for i in range(n)); s.dpos = 0
            s.fail = s.sd == "fail" or (s.sd == "flaky" and len(s.reads) % 5 == 0)
    def sta(s):
        v = s.cs
        if s.dpos < len(s.data):
            if s.fail and s.dpos >= 256: return v | 2 | 1 << 10
            return v | 1 << 21
        return v | (1 << 8 if s.data else 0)

    # ---- run until one of the watched addresses ----
    def run(s, watch, seconds, start=0x60000, count=0):
        s.limit = s.t + int(seconds * HZ); s.stop = None
        hooks = [s.u.hook_add(UC_HOOK_CODE, s.hit, name, a, a) for a, name in watch.items()]
        s.first = start
        try: s.u.emu_start(start, 0xFFFFFFF0, count=count)
        except UcError as e: s.stop = s.stop or str(e)
        for h in hooks: s.u.hook_del(h)
        return s.stop or "count"
    def hit(s, u, a, n, name):
        if s.first == a: s.first = None; return
        s.stop = name; u.emu_stop()
    def reg(s, i): return s.u.reg_read(REGS[i])
    def sctlr(s): return s.u.reg_read(UC_ARM_REG_CP_REG, (15, 0, 0, 1, 0, 0, 0))
    def policy(s, writer=False):
        if writer: s.cmds.discard(24)
        assert s.pw <= {7, 8}, f"PMIC writes {s.pw}"
        assert s.cmds <= SD_ALLOWED, f"card commands {s.cmds}"
        lo, hi = L["SLOT_FIRST"], L["SLOT_END"]
        assert all(lo <= a and a + n <= hi or (a >= 0xD000 and a + n <= 0x1D000) or a == 0x2600 or (a >= 0x100 and a + n <= 0x300) for a, n in s.reads), s.reads
        bad = [hex(a) for a in s.other if 0x101E0000 <= a < 0x101E3000 or 0x101E9000 <= a < 0x101EA000 or 0x10110000 <= a < 0x10120000]
        assert not bad, f"clock/watchdog/SDRAM/PMU writes {bad}"


L = mk.layout()
ENDS = {0x01000000: "nuttx", 0x60000: "stock", 0x20000: "loader"}


def flash_of(slot):
    f = {L["SLOT_FIRST"] + i // 512: slot[i:i + 512] for i in range(0, len(slot), 512)}
    f[0x2600] = IMAGE[:512]
    return f


def panel(x, y):
    """what the real panel's ADC reads for a tap at screen x, y (inverse of the unit's calibration)"""
    a, b, c, d, e, f = 43125, -467, -6142131, 453, -34700, 26365894
    X, Y, det = x * 65536 - c, y * 65536 - f, a * e - b * d
    return round((X * e - b * Y) / det), round((a * Y - d * X) / det), 200


def tapper(*taps):
    """taps = (start s, end s, screen x, screen y)"""
    def f(t):
        for a, b, x, y in taps:
            if a <= t < b: return panel(x, y)
        return (0, 0, 0)
    return f


def expect(name, got, want, unit):
    unit.policy()
    ok = got == want
    print(f"{'ok  ' if ok else 'FAIL'} {name}: {got} at {unit.sec():.2f} s")
    if not ok: sys.exit(1)


def handoff(u, img, pmic=(0x30, 7)):               # pmic: as the loader left it, or as the resident monitor's touch does
    copy = mk.image_copy_len(img)
    assert bytes(u.u.mem_read(0x60000, copy)) == img[:copy], "image not in place"
    assert [u.reg(i) for i in (9, 10, 11, 12)] == [LOADER[i] for i in (9, 10, 11, 12)], "boot arguments"
    assert u.u.reg_read(UC_ARM_REG_CPSR) & 0xDF == 0xDF and not u.sctlr() & 5
    assert u.gpio >> 29 & 1 and u.glue == u.glue0 | 0x200 and not u.usbreg.get(1, 0) & 0x40, "USB hand-off state"
    assert (u.preg[7], u.preg[8]) == pmic, "touch converter not as found"


def main():
    global IMAGE
    ap = argparse.ArgumentParser(); ap.add_argument("--stock"); ap.add_argument("--loader"); a = ap.parse_args()
    tmp = tempfile.mkdtemp()
    pay = os.path.join(tmp, "pay.bin"); open(pay, "wb").write(struct.pack("<I", 0xE12FFF1E) * 2000)
    img = os.path.join(tmp, "boot.bin")
    subprocess.run([sys.executable, os.path.join(HERE, "../mkboot1390.py"), os.path.join(MON, "m5.bin"), pay, img], check=True, stdout=subprocess.DEVNULL)
    IMAGE = rd(img)
    fake = test_mkslot.fake(); slot = mk.build(fake); good = flash_of(slot)
    MENU = (2.0, 2.3, 30, 60)                       # opens the menu during the countdown (it runs ~1.2 to 6.2 s)

    def boot(name, want, secs=700, **k):
        u = Unit(IMAGE, **k); r = u.run(ENDS, min(secs, 12))
        if r == "time" and secs > 12:               # everything the tests do happens in the first 12 s; then wait faster
            u.tick = 6000; r = u.run(ENDS, secs - 12, u.u.reg_read(UC_ARM_REG_PC))
        expect(name, r, want, u); return u

    u = boot("no input", "nuttx"); assert u.sec() < 7 and not u.cmds
    u = boot("PMIC does not answer", "nuttx", pmic="dead"); assert u.sec() < 7
    u = boot("conversion never ends", "nuttx", pmic="hang"); assert u.sec() < 7
    u = boot("touch stuck from power-on", "nuttx", touch=lambda t: (500, 500, 220)); assert u.sec() < 7
    u = boot("touch stuck later (menu opens, times out)", "nuttx", touch=lambda t: (500, 500, 220) if t > 2 else (0, 0, 0)); assert 300 < u.sec() < 320
    u = boot("noisy panel", "nuttx", touch=lambda t: (5, 5, 220) if t > 2 and int(t * 4) & 1 else (0, 0, 0)); assert u.sec() < 620
    net = bytes((0xF5,)) + bytes(63)
    u = boot("0xf5 packets do not stop autoboot", "nuttx", usb=[(1.5 + i / 20, net) for i in range(20)]); assert u.sec() < 7 and not u.usb
    u = boot("host command cancels", "time", 8, usb=[(2, struct.pack("<BBHII", ord("V"), 0, 7, 0, 0))])
    assert any(p[:1] == b"v" and b"stream L" in p for p in u.sent)
    boot("power key held = monitor", "time", 30, key=lambda t: 0.5 < t < 6)

    u = boot("touch menu, Garmin", "stock", flash=good, touch=tapper(MENU, (5, 5.3, 350, 120), (6, 6.3, 120, 120))); handoff(u, fake)
    u = boot("same with card read errors", "stock", flash=good, sd="flaky", touch=tapper(MENU, (6, 6.3, 350, 120), (7, 7.3, 120, 120))); handoff(u, fake)
    u = boot("power key menu, Garmin", "stock", flash=good, key=lambda t: 2 < t < 2.2 or 5 < t < 5.2 or 6 < t < 8); handoff(u, fake)
    boot("touch menu, NuttX", "nuttx", flash=good, touch=tapper(MENU, (5, 5.3, 120, 120)))
    boot("touch menu, monitor", "time", 30, flash=good, touch=tapper(MENU, (5, 5.3, 120, 205)))
    u = Unit(IMAGE, flash=good, touch=tapper(MENU, (5, 5.3, 120, 205))); u.run(ENDS, 8); u.tick = 6000
    expect("  no PC within 3 min: NuttX", u.run(ENDS, 300, u.u.reg_read(UC_ARM_REG_PC)), "nuttx", u); assert 180 < u.sec() < 200
    u = Unit(IMAGE, flash=good, touch=tapper(MENU, (5, 5.3, 120, 205)), usb=[(9, struct.pack("<BBHII", ord("V"), 0, 7, 0, 0))])
    u.run(ENDS, 12); u.tick = 6000; expect("  a PC command keeps the monitor", u.run(ENDS, 300, u.u.reg_read(UC_ARM_REG_PC)), "time", u)
    boot("Garmin tapped, answered NO", "nuttx", flash=good, touch=tapper(MENU, (5, 5.3, 350, 120), (6, 6.3, 350, 120), (7, 7.3, 120, 120)))
    bad_spot = lambda x, y: (lambda t: panel(x, y) if t > 2 and int(t * 4) & 1 else (0, 0, 0))
    u = boot("bad spot over Garmin: never starts it", "nuttx", flash=good, touch=bad_spot(350, 120)); assert u.sec() < 620
    for at in (9.0, 9.1, 9.15): boot(f"short key press at {at} s is not a hold", "nuttx", flash=good, touch=tapper(MENU), key=lambda t, a=at: 5 < t < 5.25 or a < t < a + .25)
    GAR = (MENU, (5, 5.3, 350, 120), (6, 6.3, 120, 120))
    LDR = (MENU, (5, 5.3, 350, 205), (6, 6.3, 120, 120))
    sects = lambda b: {0x100 + i // 512: b[i:i + 512].ljust(512, b"\xff") for i in range(0, 0x40000, 512)}
    boot("factory loader: unknown version refused, NuttX follows", "nuttx", flash={**good, **sects(bytes(0x40000))}, touch=tapper(*LDR))
    boot("factory loader: card read fails", "nuttx", flash=good, sd="fail", touch=tapper(*LDR))
    boot("factory loader not offered after reboot 9", "nuttx", flash=good, touch=tapper(*LDR), mmu=False, regs={0: 0x60000, 14: 0x01012345})
    if a.loader:                                    # boot_preboot_20000.bin of 6.30
        real = rd(a.loader).ljust(0x40000, b"\xff")
        u = boot("factory loader", "loader", flash={**good, **sects(real)}, touch=tapper(*LDR))
        assert bytes(u.u.mem_read(0x20000, 0x40000)) == real, "loader not in place"
        assert [u.reg(i) for i in (9, 10, 11, 12)] == [0, 0, 0, 4] and u.u.reg_read(UC_ARM_REG_CPSR) & 0xDF == 0xDF
        assert max(x + n for x, n in u.reads) <= L["SLOT_END"] and u.gpio >> 29 & 1 and not u.usbreg.get(1, 0) & 0x40
        r = u.run({0x30454: "main"}, u.sec() + 20, 0x20000)
        assert r == "main" and u.reg(0) == 4, (r, hex(u.u.reg_read(UC_ARM_REG_PC)), u.reg(0))
        print("     its start-up code reaches its main with reason 4")
    u = boot("menu left alone", "nuttx", flash=good, touch=tapper(MENU)); assert 300 < u.sec() < 320
    boot("no copy: Garmin cannot be chosen", "nuttx", touch=tapper(*GAR), flash={0x2600: IMAGE[:512]})
    b = dict(good); s0 = L["SLOT_FIRST"]; b[s0 + 50] = bytes(512); boot("damaged copy", "nuttx", flash=b, touch=tapper(*GAR))
    b = dict(good); b[s0] = b"\0" + b[s0][1:]; boot("damaged header", "nuttx", flash=b, touch=tapper(*GAR))
    boot("card read fails", "nuttx", flash=good, sd="fail", touch=tapper(*GAR))
    boot("card dead", "nuttx", flash=good, sd="dead", touch=tapper(*GAR))
    boot("started by NuttX's reboot 9 (not the loader)", "nuttx", flash=good, touch=tapper(*GAR), mmu=False, regs={0: 0x60000, 14: 0x01012345})
    boot("loader came from its update mode (reason 11)", "nuttx", flash=good, touch=tapper(*GAR), regs={**LOADER, 12: 11})

    u = Unit(IMAGE, flash=good); u.run(ENDS, 9); t = u.sec()                          # NuttX's "reboot"
    u.u.mem_write(0x3DFF000, struct.pack("<2I", 0x4D524157, 0x3530354D)); u.u.reg_write(UC_ARM_REG_LR, 0x01012345)
    u.touch = tapper((t + 12, t + 12.3, 100, 100), (t + 15, t + 15.3, 350, 120), (t + 17, t + 17.3, 120, 120))
    expect("warm restart stays in the monitor", u.run(ENDS, 11), "time", u)
    expect("  then a tap: menu, no Garmin, NuttX", u.run(ENDS, 20, u.u.reg_read(UC_ARM_REG_PC)), "nuttx", u)

    # ---- RAM programs, called by the resident monitor (state as after "nuvimon run") ----
    def resident(regs=LOADER):
        u = Unit(IMAGE, usb=[(2, struct.pack("<BBHII", ord("V"), 0, 7, 0, 0))], regs=regs); u.run(ENDS, 3)
        u.cmds = set(); return u
    def call(u, addr, blob, secs=120):              # like the 'X' command: r0 = api, returns to a parking address
        u.u.mem_write(addr, blob); u.u.mem_write(0x3C00000, struct.pack("<I", 0xEAFFFFFE))
        api = IMAGE.find(struct.pack("<I", 1) + b"", 0)
        api = next(o for o in range(0, 0xA000, 4) if struct.unpack_from("<I", IMAGE, o)[0] == 1 and
                   all(0x60000 <= x < 0x6A000 for x in struct.unpack_from("<4I", IMAGE, o + 4)))
        u.u.reg_write(UC_ARM_REG_R0, 0x60000 + api); u.u.reg_write(UC_ARM_REG_LR, 0x3C00000); u.sent = []
        r = u.run({**ENDS, 0x3C00000: "returned"}, secs, addr)
        return r, u.reg(0), b"".join(p[4:] for p in u.sent if p[:1] == b"o").decode()

    chk = mk.with_stub(os.path.join(RP, "stockram.bin"), slot, 0); go = mk.with_stub(os.path.join(RP, "stockram.bin"), slot, mk.GO)
    u = resident(); r, v, out = call(u, mk.STUB_ADDR, chk); expect(f"stockram check ({v:#x})", (r, v), ("returned", 0x57000200), u)
    assert "r12=00000001" in out and "check only" in out
    u = resident(); r, v, out = call(u, mk.STUB_ADDR, go); expect("stockram start", r, "stock", u); handoff(u, fake, (0, 5))
    bad = bytearray(go); bad[0x1000 + 512 + 999] ^= 4
    u = resident(); r, v, out = call(u, mk.STUB_ADDR, bytes(bad)); expect("stockram damaged upload", (r, v), ("returned", 0x57000101), u)
    u = resident({0: 0x60000, 14: 0x1234}); r, v, out = call(u, mk.STUB_ADDR, go); expect("stockram after NuttX", (r, v), ("returned", 0x57000108), u)
    # check-only upload, then the RAM-linked monitor offers that copy without any slot on the card
    u = resident(); call(u, mk.STUB_ADDR, chk); t = u.sec(); save = bytes(u.u.mem_read(0x7A000, 0x3000))
    u.touch = tapper((t + 2, t + 2.3, 30, 60), (t + 5, t + 5.3, 350, 120), (t + 6, t + 6.3, 120, 120))
    r, v, out = call(u, 0x02000000, rd(os.path.join(MON, "m5_ram.bin"))); expect("RAM monitor, uploaded copy", r, "stock", u); handoff(u, fake, (0, 5))
    assert not u.reads
    u = resident(); r, v, out = call(u, 0x02000000, rd(os.path.join(MON, "m5_ram.bin"))); expect("RAM monitor, no input", r, "nuttx", u)
    assert bytes(u.u.mem_read(0x7A000, 0x3000)) == save, "resident monitor's save area touched"

    wr = mk.with_stub(os.path.join(RP, "slotwrite.bin"), slot, mk.ARM)              # even with the arm word: no write code
    u = resident(); u.flash = good; r, v, out = call(u, mk.STUB_ADDR, wr); expect(f"slotwrite compare, same ({v:#x})", (r, v), ("returned", 0x51000000), u)
    u = resident(); u.flash = {0x2600: IMAGE[:512]}; r, v, out = call(u, mk.STUB_ADDR, wr); expect("slotwrite compare, empty slot", (r, v), ("returned", 0x51000100), u)

    # the armed writer, on the emulated card only: writes exactly the slot's sectors, nothing without the arm word
    arm = os.path.join(RP, "slotwrite_armed.bin"); n = len(slot) // 512; s0 = L["SLOT_FIRST"]
    for word, old, want, res in ((0, {}, set(), 0x51000100), (mk.ARM, {s0 + 9: bytes(512)}, set(range(s0, s0 + n)), 0x51000000)):
        u = resident(); u.flash = {0x2600: IMAGE[:512], **old}; r, v, out = call(u, mk.STUB_ADDR, mk.with_stub(arm, slot, word))
        assert u.written == want, "wrong sectors written"
        u.policy(True); expect(f"armed writer, arm word {word:#x}, {len(want)} sectors", (r, v), ("returned", res), u)
    # a card that fails reads and claims sector addressing (that reply has no CRC): stop, never write elsewhere
    class Liar(Unit):
        def sd_w(s, r, v):
            super().sd_w(r, v)
            if r == 0x0C and v & 0x400 and v & 63 == 1: s.rsp = 0xC0FF8080
            if r == 0x0C and v & 0x400 and v & 63 == 17 and s.other[0x101F6008] // 512 == s.badk: s.fail = True
    for k in (0, 1, 512):
        u = resident(); u.__class__ = Liar; u.badk = s0 + k; u.flash = {0x2600: IMAGE[:512]}
        r, v, out = call(u, mk.STUB_ADDR, mk.with_stub(arm, slot, mk.ARM)); u.policy(True)
        assert u.written <= set(range(s0, s0 + n)) and (k or not u.written), "wrote outside the slot"
        expect(f"armed writer, sector {k} unreadable ({v:#x})", (r, v), ("returned", 0x51000003 if k < n else 0x51000000), u)
    big = bytearray(IMAGE[:512]); struct.pack_into("<I", big, 4, 0x60000 + (s0 - 0x2600) * 512)
    u = resident(); u.flash = {0x2600: bytes(big)}; r, v, out = call(u, mk.STUB_ADDR, mk.with_stub(arm, slot, mk.ARM))
    assert not u.written; expect("armed writer, our image reaches the slot", (r, v), ("returned", 0x51000004), u)

    if a.stock:
        real = rd(a.stock); rs = mk.build(real)
        u = boot("real image from the slot", "stock", flash=flash_of(rs), touch=tapper(MENU, (14, 14.3, 350, 120), (15, 15.3, 120, 120)))
        handoff(u, real); assert max(x + n for x, n in u.reads) == L["SLOT_FIRST"] + 1 + (len(real) + 511) // 512
        u.tick = 3000; low = []
        u.u.hook_add(UC_HOOK_MEM_WRITE, lambda uc, acc, ad, n, v, d: low.append(ad), None, 0, 0x3F)
        r = u.run({}, 60, u.u.reg_read(UC_ARM_REG_PC), count=60000000)
        print(f"     its first 60 M instructions: stopped by {r}, pc {u.u.reg_read(UC_ARM_REG_PC):#x}, "
              f"{len(low)} writes to the exception vectors")
        assert r in ("count", "time") and len(low) >= 16
    r7 = os.environ.get("NUVI_FW_057F")
    if r7:
        d = rd(r7); u = resident(); u.flash = {0xD000 + i // 512: d[i:i + 512].ljust(512, b"\xff") for i in range(0, len(d), 512)}
        r, v, out = call(u, 0x01000000, rd(os.path.join(RP, "region7f.bin"))); expect("region7f, 6.30 resources", (r, v), ("returned", 0x7F000000), u)
        u.flash[0xE000] = bytes(512); r, v, out = call(u, 0x01000000, rd(os.path.join(RP, "region7f.bin"))); expect("region7f, one sector changed", (r, v), ("returned", 0x7F000001), u)
    print("all ok")


if __name__ == "__main__":
    main()
