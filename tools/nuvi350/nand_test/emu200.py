#!/usr/bin/env python3
"""Runs the real start menu of the nuvi 200 or 350 (dual200.bin, dual350.bin: told by the name) in an ARM926 emulator with a screen, the touch panel, the power switch and a
read-only NAND, and plays taps on it.  Needs `pip install unicorn`, and lz4 for python3.  Touches no device.
  emu200.py dualXXX.bin OUTDIR [SCENARIO ...]        all scenarios run in parallel (JOBS=3); screens go to OUTDIR/*.rgb565
What it cannot show: real timing, the real panel, USB, and whether the original firmware likes the real hardware state."""
import os, random, struct, subprocess, sys
from unicorn import *
from unicorn.arm_const import *

HERE = os.path.dirname(os.path.abspath(__file__))
FB, HZ, STEP = 0x11F69F80, 32768, 24
# a tap on the screen -> raw ADC values, the inverse of the panel calibration in main.c
raw = lambda px, py: (round((20179210 - 65536 * py) / 24245), round((65536 * px + 4256974) / 28824))
IS350 = len(sys.argv) > 1 and "350" in os.path.basename(sys.argv[1])
RGN, NAND_ID, KEY_REG, KEY_BIT = (0x1B, b"\xec\xd3\x51\x95\x58", 0xFFFBE42C, 8) if IS350 else (0x17, b"\xad\xdc\x80\x95\xad", 0xFFFBB42C, 1)
PPL, LINES = (240, 320) if IS350 else (320, 240)
if IS350:
    FB = 0x11FDA7E0

    def raw(px, py):                        # TSC2046: solve the calibration in main.c for the raw values
        a, b, c, d, e, f = -34, -5611, 22051236, -4250, -92, 16406457
        u, v, k = px * 65536 + 32768 - c, py * 65536 + 32768 - f, a * e - b * d
        return round((u * e - b * v) / k), round((a * v - d * u) / k)
NUTTX, GARMIN, MON, YES, NO = (80, 95), (240, 95), (160, 160), (80, 95), (240, 95)
ANY = (300, 230)
tap = lambda t, p: (t, t + 0.15, p)


class Unit:
    def __init__(s, image, nand, touch=(), key=(), warm=False, lcd=True, shots=()):
        s.t = 0; s.nand, s.touch, s.key, s.lcd = nand, touch, key, lcd; s.shots = dict(shots); s.pics = {}
        s.cmd = 0; s.addr = []; s.col = s.row = 0; s.mode = {}; s.conv = 0; s.end = None; s.limit = 30
        s.reg = {0xFFFB0404: 0x30000, 0xFFFB0408: 0x80000000, 0xFFFB4080: 0x3001, 0xFFFB7810: 0x80, 0xFFFE6014: 1, 0xFFFE6018: 1,
                 0xFFFE6030: 8, 0xFFFE6024: 0x40, 0xFFFE10EC: 0x3A}
        s.spi = []; s.flip = 0
        if IS350: s.reg.update({0xFFFB0C10: 0, 0xFFFB0C14: 1, 0xFFFB0C24: 0, 0xFFFB0C28: 0, 0xFFFB2424: 0x1862, 0xFFFB242C: 0xFFFFFF38, 0xFFFB2438: 0xFFFFFF9C})
        if lcd:
            end = FB + 32 + 320 * 240 * 2 - 2
            s.reg.update({0xFFFEC000: 0x81, 0xFFFEC004: PPL - 1, 0xFFFEC008: LINES - 1, 0xFFFEE3C8: FB & 0xFFFF, 0xFFFEE3CA: FB >> 16, 0xFFFEE3CC: end & 0xFFFF, 0xFFFEE3CE: end >> 16})
        u = s.u = Uc(UC_ARCH_ARM, UC_MODE_ARM); u.ctl_set_cpu_model(UC_CPU_ARM_926)
        u.mem_map(0x10000000, 0x2000000)
        u.mmio_map(0x0C000000, 0x1000, s.nr, None, s.nw, None)
        u.mmio_map(0xFFFB0000, 0x40000, s.mr, None, s.mw, None)
        u.mem_write(0x10040000, image)
        if warm: u.mem_write(0x11E42014, struct.pack("<I", 1))
        u.reg_write(UC_ARM_REG_CPSR, 0xDF); u.reg_write(UC_ARM_REG_R12, 12 if warm else 2)
        u.hook_add(UC_HOOK_MEM_INVALID, s.bad); u.hook_add(UC_HOOK_INTR, s.svc)
        lo, hi = FB + 32, FB + 32 + 153600                 # nothing but the pixels may be written near the framebuffer
        u.hook_add(UC_HOOK_MEM_WRITE, lambda u, a, ad, n, v, d: s.stop(f"write next to the screen {ad:#x}") if not (lcd and lo <= ad and ad + n <= hi) else None, begin=0x11F00000, end=0x11FFFFFF)

    def stop(s, why):
        if s.end is None: s.end = why
        s.u.emu_stop()
    def bad(s, u, acc, a, n, v, d): s.stop(f"bad access {a:#x} pc {u.reg_read(UC_ARM_REG_PC):#x}"); return False
    def svc(s, u, n, d): s.stop({42: "NuttX", 43: "Garmin"}.get(u.reg_read(UC_ARM_REG_R0), f"exception {n}"))
    def sec(s): return s.t / HZ
    def pen(s): return next((p for a, b, p in s.touch if a <= s.sec() < b), None)

    def adc(s, inp):
        p = s.pen()
        if p is None: return 0
        if p == "light": return 300 if s.mode.get("m") == 0 else 5       # pressed, position useless
        x, y = raw(*p)
        return {0: x, 1: y}.get(inp, 500) if s.mode.get("m") != 2 else 500

    def mr(s, u, o, n, d):
        a = 0xFFFB0000 + o
        if a == 0xFFFBC410:
            s.t += STEP
            for t in [t for t in s.shots if s.sec() >= t]: s.pics[s.shots.pop(t)] = bytes(s.u.mem_read(FB + 32, 153600))
            if s.sec() > s.limit: s.stop("time")
            return s.t
        if a == KEY_REG:
            v = 0 if any(x <= s.sec() < y for x, y in s.key) else KEY_BIT
            return v | (0 if s.pen() else 1 << 14) if IS350 else v
        if IS350:
            if a == 0xFFFBE434: return 0xEEB9
            if a == 0xFFFBE430: return 6
            if a == 0xFFFB0C30: return 3
            if a == 0xFFFB0C38: return s.spi.pop(0) if s.spi else 0
        if a == 0xFFFE6034: return s.conv
        return s.reg.get(a, 0)
    def mw(s, u, o, n, v, d):
        a = 0xFFFB0000 + o
        if IS350 and a == 0xFFFB0C34: s.tx = v
        elif IS350 and a == 0xFFFB0C2C:
            if v & 2:                                          # command: 0xd1 = X, 0x91 = Y, answer after a dummy word
                p = s.pen(); x, y = (0, 0) if not p else (1500, 1500) if p == "light" else raw(*p)
                if p == "light": s.flip ^= 1; x += 300 * s.flip; y += 300 * s.flip
                w = {0xD1: x, 0x91: y}.get(s.tx, 0) << 3; s.spi = [0, w >> 8, 0, w & 255]
        elif a == 0xFFFE6020: s.conv = s.adc(v >> 12 & 7)
        elif a == 0xFFFBE4F0: s.g1 = v
        elif a == 0xFFFBB4F0: s.mode["m"] = {6: 0, 0: 1, 2: 2}.get(v, 9)
        elif 0xFFFEC000 <= a < 0xFFFEC100 or 0xFFFEE300 <= a < 0xFFFEE400: s.stop(f"LCD register written {a:#x}")
        elif a in s.reg and a < 0xFFFB4000: s.reg[a] = v

    def nr(s, u, o, n, d):
        if n != 1 or o: s.stop(f"NAND read at {o:#x}"); return 0
        if s.cmd == 0x70: return 0xC0
        if s.cmd == 0x90: s.col += 1; return (NAND_ID + bytes(9))[min(s.col - 1, 9)]
        s.col += 1
        i = s.row * 2112 + s.col - 1
        return s.nand[i] if s.col <= 2112 and i < len(s.nand) else 0xFF
    def nw(s, u, o, n, v, d):
        if o & 7 == 4: s.addr.append(v); return
        if o & 7 != 2 or v not in (0xFF, 0x70, 0x90, 0x00, 0x30): s.stop(f"NAND: not a read command {o:#x} {v:#x}"); return
        if v == 0x00 and s.cmd == 0x70 and s.addr == []: s.cmd = 0x30; return      # back to data after a status read
        if v in (0x00, 0x90): s.addr = []; s.col = 0
        if v == 0x30:
            c0, c1, *r = s.addr; s.col = c0 | c1 << 8; s.row = r[0] | r[1] << 8 | r[2] << 16; s.addr = []
        s.cmd = v

    def run(s, limit=30):
        s.limit = limit
        try: s.u.emu_start(0x10040000, 0xFFFFFFFC)
        except UcError as e: s.end = s.end or str(e)
        return s.end, round(s.sec(), 1)


def nand(a, b):
    img = bytearray(b"\xff" * (0x70 * 64 * 2112))
    for blk, f in ((RGN + 1, a), (RGN + 24, b)):
        for i in range(0, len(f), 2048):
            o = (blk * 64 + i // 2048) * 2112; img[o:o + len(f[i:i + 2048])] = f[i:i + 2048]
    return img


def scenarios(a, b):
    bad = bytearray(b); bad[5000] ^= 0xFF
    bada = bytearray(a); bada[5000] ^= 0xFF
    N, NG, BG, BA, E = (a, b), (a, b""), (a, bytes(bad)), (bytes(bada), b), (b"", b"")
    # name: slots, arguments, expected end, expected seconds from..to, time limit
    return {
        "countdown": (N, dict(shots={2: "countdown", 5.05: "loading"}), "NuttX", 4.9, 6.5, 30),
        "touch_nuttx": (N, dict(touch=[tap(1, ANY), tap(8, NUTTX)], shots={7: "menu"}), "NuttX", 8, 9.5, 30),
        "menu_waits": (N, dict(touch=[tap(1, ANY)]), "time", 40, 41, 40),
        "first_touch_on_garmin": (N, dict(touch=[(1, 3, GARMIN)], shots={6: "first_touch"}), "time", 15, 16, 15),
        "garmin_yes": (N, dict(touch=[tap(1, ANY), tap(3, GARMIN), tap(5, YES)], shots={4.5: "confirm"}), "Garmin", 5, 7, 30),
        "garmin_no": (N, dict(touch=[tap(1, ANY), tap(3, GARMIN), tap(5, NO)], shots={7: "after_no"}), "time", 12, 13, 12),
        "garmin_no_then_nuttx": (N, dict(touch=[tap(1, ANY), tap(3, GARMIN), tap(5, NO), tap(7, NUTTX)]), "NuttX", 7, 8.5, 30),
        "garmin_missing": (NG, dict(touch=[tap(1, ANY), tap(3, GARMIN), tap(5, YES)], shots={2.5: "no_garmin"}), "NuttX", 5, 6.5, 30),
        "garmin_damaged": (BG, dict(touch=[tap(1, ANY), tap(3, GARMIN), tap(5, YES)], shots={9: "damaged"}), "time", 12, 13, 12),
        "nuttx_damaged": (BA, dict(shots={9: "nuttx_damaged"}), "time", 12, 13, 12),
        "nuttx_damaged_garmin": (BA, dict(touch=[tap(9, GARMIN), tap(11, YES)]), "Garmin", 11, 13, 30),
        "empty_flash": (E, dict(shots={2: "empty", 14: "empty_menu"}), "time", 15, 16, 15),
        "monitor": (N, dict(touch=[tap(1, ANY), tap(3, MON), tap(6, ANY), tap(8, NUTTX)], shots={5: "monitor"}), "NuttX", 8, 9.5, 30),
        "monitor_left_alone": (N, dict(touch=[tap(1, ANY), tap(3, MON)]), "NuttX", 183, 186, 200),
        "forgotten_menu": (N, dict(touch=[tap(1, ANY)]), "NuttX", 301, 304, 320),
        "warm": (N, dict(warm=True, shots={3: "warm"}), "time", 20, 21, 20),
        "warm_nuttx": (N, dict(warm=True, touch=[tap(2, NUTTX)]), "NuttX", 2, 3.5, 30),
        "switch_still_held_from_power_on": (N, dict(key=[(0, 3)]), "NuttX", 4.9, 6.5, 30),
        "switch_stuck": (N, dict(key=[(0, 999)]), "NuttX", 4.9, 6.5, 30),
        "switch_garmin": (N, dict(key=[(1, 1.2), (2, 2.2), (3, 4.5)], shots={2.8: "switch"}), "Garmin", 3.8, 6, 30),
        "switch_hold_nuttx": (N, dict(key=[(1, 1.2), (3, 4.5)]), "NuttX", 3.8, 5.5, 30),
        "switch_held": (N, dict(key=[(1, 5)], shots={7: "held"}), "time", 10, 11, 10),
        "panel_stuck": (N, dict(touch=[(0, 999, GARMIN)]), "NuttX", 4.9, 6.5, 30),
        "light_touch": (N, dict(touch=[(1, 3, "light")]), "NuttX", 4.9, 6.5, 30),
        "no_screen": (N, dict(lcd=False), "NuttX", 4.9, 6.5, 30),
    }


def one(name, image, out):
    sc = scenarios(open(f"{out}/a.slot", "rb").read(), open(f"{out}/b.slot", "rb").read())[name]
    u = Unit(open(image, "rb").read(), nand(*sc[0]), **sc[1])
    end, t = u.run(sc[5])
    for n, p in u.pics.items(): open(f"{out}/{n}.rgb565", "wb").write(p)
    ok = end == sc[2] and sc[3] <= t <= sc[4] and len(u.pics) == len(sc[1].get("shots", {}))
    print(f"  {'ok    ' if ok else 'FAILED'} {name}: {end} after {t} s" + ("" if ok else f", expected {sc[2]} {sc[3]}..{sc[4]} s"))
    return 0 if ok else 1


if __name__ == "__main__":
    if len(sys.argv) < 3: sys.exit(__doc__)
    image, out, names = sys.argv[1], sys.argv[2], sys.argv[3:]
    if len(names) == 1: sys.exit(one(names[0], image, out))
    os.makedirs(out, exist_ok=True)
    subprocess.run(["python3", f"{HERE}/mkslots.py", f"{out}/a.slot", f"{out}/b.slot"] + ["350"] * IS350, check=True)
    names = names or list(scenarios(b"\0" * 9999, b"\0" * 9999))
    names.sort(key=lambda n: n not in ("forgotten_menu", "monitor_left_alone"))     # the long ones first
    from concurrent.futures import ThreadPoolExecutor
    with ThreadPoolExecutor(int(os.environ.get("JOBS", "3"))) as ex:
        res = list(ex.map(lambda n: subprocess.run([sys.executable, __file__, image, out, n], capture_output=True, text=True), names))
    for r in res: print(r.stdout.rstrip() or r.stderr[-500:])
    bad = sum(r.returncode != 0 for r in res)
    print(f"emu200: {len(res) - bad} of {len(res)} OK"); sys.exit(bad != 0)
