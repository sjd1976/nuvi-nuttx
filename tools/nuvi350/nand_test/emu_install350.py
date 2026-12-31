#!/usr/bin/env python3
"""Runs the real install350.bin in an ARM926 emulator against a simulated flash chip.  Touches no device.
  emu_install350.py IMAGE.bin BACKUP.bin [TEST ...]       BACKUP = blocks 0..0x68 from backup350.py.  Needs `pip install unicorn`"""
import os, struct, sys
from concurrent.futures import ProcessPoolExecutor
from unicorn import *
from unicorn.arm_const import *
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE + "/..")
import spare350
from install350 import *
FULL, LO, HI = 2112, 0x1B, 0x69
API, RET = 0x10180000, 0x10181000


class Chip:
    def __init__(s, backup, **bad):
        s.bad = bad; s.mem = {}; s.erased = set(); s.count = [0, 0]; s.touched = set()
        s.backup = backup; s.cmd = 0; s.addr = []; s.col = 0; s.row = 0; s.st = 0; s.buf = bytearray(); s.cut = False; s.illegal = None
    def page(s, r):
        d = s.stored(r)
        if r // 64 == s.bad.get("factory") and r % 64 == s.bad.get("at", 0) and r // 64 not in s.erased: d = d[:2048] + s.bad["mark"] + d[2048 + len(s.bad["mark"]):]
        return d
    def stored(s, r):
        if r in s.mem: return s.mem[r]
        if r // 64 in s.erased or r // 64 >= HI: return b"\xff" * FULL
        d = s.backup[r * 2048:r * 2048 + 2048]
        if d == b"\xff" * 2048 or s.bad.get("noboot") and r // 64 == 4: return b"\xff" * FULL
        return d + spare350.spare(r, d)
    def step(s, kind, r):
        if not LO <= r // 64 < HI: s.illegal = (kind, hex(r // 64)); return False
        s.touched.add(r // 64); s.count[kind] += 1
        if s.bad.get("cut") == s.count[1] and kind: s.cut = True
        return not s.cut
    def write(s, o, v):
        if o == 4: s.addr.append(v); return
        if o == 0:
            if s.cmd == 0x80: s.buf.append(v)
            return
        if v == 0x00 and s.cmd == 0x70: s.cmd = 0x30; s.addr = []; return
        if v in (0x00, 0x90, 0x60, 0x80): s.addr = []; s.col = 0; s.buf = bytearray()
        if v == 0x30: s.col = s.addr[0] | s.addr[1] << 8; s.row = s.addr[2] | s.addr[3] << 8 | s.addr[4] << 16; s.cur = s.page(s.row)
        elif v == 0xD0:
            assert s.cmd == 0x60 and len(s.addr) == 3
            r = s.addr[0] | s.addr[1] << 8 | s.addr[2] << 16; assert r % 64 == 0; s.st = 0
            if s.step(0, r):
                if s.bad.get("erase") == r // 64: s.st = 1
                else:
                    s.erased.add(r // 64)
                    for i in range(r, r + 64): s.mem.pop(i, None)
        elif v == 0x10:
            assert s.cmd == 0x80 and len(s.addr) == 5 and s.addr[:2] == [0, 0] and len(s.buf) == FULL
            r = s.addr[2] | s.addr[3] << 8 | s.addr[4] << 16; s.st = 0
            if s.step(1, r):
                if s.bad.get("program") == s.count[1]: s.st = 1
                old = s.page(r); new = (int.from_bytes(old, "big") & int.from_bytes(s.buf, "big")).to_bytes(FULL, "big")
                if s.bad.get("bit") == s.count[1]: new = bytes([new[0] ^ 1]) + new[1:]
                s.mem[r] = new
        elif v not in (0x00, 0x60, 0x70, 0x80, 0x90, 0xFF): s.illegal = ("command", hex(v))
        s.cmd = v
    def read(s, o):
        if s.cmd == 0x70: return (0 if s.bad.get("wp") else 0x80) | 0x40 | s.st
        if s.cmd == 0x90:
            s.col += 1; return ((b"\xad\xdc\x80\x95\xad" if s.bad.get("chip") else b"\xec\xd3\x51\x95\x58") + bytes(9))[min(s.col - 1, 9)]
        s.col += 1
        return s.cur[s.col - 1] if s.col <= FULL else 0xFF


def run(chip, rec, cmd):
    out = []
    u = Uc(UC_ARCH_ARM, UC_MODE_ARM); u.ctl_set_cpu_model(UC_CPU_ARM_926); u.mem_map(0x10000000, 0x2000000)
    def rd(u, o, n, x): return chip.read(o)
    def wr(u, o, n, v, x):
        chip.write(o, v & 255)
        if chip.cut or chip.illegal: u.emu_stop()
    u.mmio_map(0x0C000000, 0x1000, rd, None, wr, None)
    for a, d in ((PROG, PROGRAM.read_bytes()), (DATA, rec), (CMD, cmd), (API, struct.pack("<5I", 1, API + 32, API + 36, API + 36, API + 36)), (API + 32, struct.pack("<2I", 0xE12FFF1E, 0xE12FFF1E))): u.mem_write(a, d)
    u.hook_add(UC_HOOK_CODE, lambda u, a, n, x: out.append(bytes(u.mem_read(u.reg_read(UC_ARM_REG_R0), u.reg_read(UC_ARM_REG_R1))).decode()), begin=API + 32, end=API + 32)
    # the program may only write to itself, the command block and its stack
    def guard(u, t, a, n, v, x):
        if not (PROG <= a < PROG + 0x4000 or CMD <= a < CMD + 16 or 0x11FE0000 <= a): chip.illegal = ("RAM write", hex(a)); u.emu_stop()
    u.hook_add(UC_HOOK_MEM_WRITE, guard, begin=0x10000000, end=0x11FFFFFF)
    u.reg_write(UC_ARM_REG_SP, 0x11FF0000); u.reg_write(UC_ARM_REG_R0, API); u.reg_write(UC_ARM_REG_LR, RET)
    u.emu_start(PROG, RET)
    return "".join(out)


def one(job):
    name, image, backup, bad, write, want = job
    rec, count = records(image); chip = Chip(backup, **bad); cmd = command(rec, count, write)
    if name == "RAM damaged": rec = rec[:99] + bytes([rec[99] ^ 1]) + rec[100:]
    if name == "page number too high": rec = rec[:-2116] + struct.pack("<I", 78 * 64) + rec[-2112:]; cmd = command(rec, count, write)
    if name == "wrong command": cmd = b"\0" * 16
    text = run(chip, rec, cmd); ok = want in text and not chip.illegal
    full = image + b"\xff" * (78 * 131072 - len(image))
    good = all(chip.page(LO * 64 + p)[:2048] == full[p * 2048:p * 2048 + 2048] for p in range(78 * 64))
    if want.startswith("INST"): ok &= good and chip.touched == set(range(LO, HI))
    elif not write or name in ("other chip", "write-protected", "no boot block", "RAM damaged", "page number too high", "wrong command") or "factory" in bad and want == "bad block": ok &= not chip.touched
    else:                                  # interrupted: the boot block must not find the end mark, then it enters the factory loader
        end = struct.unpack_from("<I", image, 4)[0] - BASE
        area = b"".join(chip.page(LO * 64 + p)[:2048] for p in range(end // 2048 + 1))
        ok &= area[end:end + 2] == b"\xff\xff" and image[end:end + 2] == b"\x5a\xa5"
    if "cut" in bad:                                                       # and a second run repairs it
        chip.bad = {}; chip.cut = False; ok &= "INSTALLED" in run(chip, *[records(image)[0], command(rec, count, True)])
        ok &= all(chip.page(LO * 64 + p)[:2048] == full[p * 2048:p * 2048 + 2048] for p in range(78 * 64)) and not chip.illegal
    return ok, f"  {'ok    ' if ok else 'FAILED'} {name}: {text.strip().splitlines()[-1] if text.strip() else '-'} (erased {chip.count[0]}, written {chip.count[1]}) {chip.illegal or ''}"


if __name__ == "__main__":
    if len(sys.argv) < 3: sys.exit(__doc__)
    im, bk = open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read()
    stock = bk[LO * 131072:][:8949760]
    jobs = [("install", im, bk, {}, True, "INSTALLED"), ("Garmin's software back", stock, bk, {}, True, "INSTALLED"),
            ("check only", im, bk, {}, False, "check OK"), ("check of what is installed", stock, bk, {}, False, "different now 00000000"),
            ("other chip", im, bk, {"chip": 1}, True, "other flash chip"), ("write-protected", im, bk, {"wp": 1}, True, "write-protected"),
            ("no boot block", im, bk, {"noboot": 1}, True, "boot block not found"), ("RAM damaged", im, bk, {}, True, "damaged in RAM"),
            ("page number too high", im, bk, {}, True, "page list"), ("wrong command", im, bk, {}, True, "command"),
            ("bad block, empty", im, bk, {"factory": 0x64, "mark": b"\0"}, True, "bad block"), ("bad block, page 1", im, bk, {"factory": 0x66, "at": 1, "mark": b"\0"}, True, "bad block"),
            ("bad block, all 0, in use", im, bk, {"factory": 0x20, "mark": bytes(64)}, False, "bad block"), ("half-written page number", im, bk, {"factory": 0x21, "mark": b"\x7f\x7a\xff"}, True, "INSTALLED"),
            ("worn block", im, bk, {"erase": 0x30}, True, "erase, block"), ("write error", im, bk, {"program": 1500}, True, "write, page"),
            ("flipped bit", im, bk, {"bit": 700}, True, "read back, page"), ("power cut early", im, bk, {"cut": 1}, True, "writing"),
            ("power cut late", im, bk, {"cut": records(im)[1]}, True, "writing")]
    if len(sys.argv) > 3: jobs = [j for j in jobs if j[0] in sys.argv[3:]]
    res = []
    with ProcessPoolExecutor(3) as ex:
        for r in ex.map(one, jobs): res.append(r); print(r[1], flush=True)
    print(f"emu_install350: {sum(r[0] for r in res)} of {len(res)} OK"); sys.exit(not all(r[0] for r in res))
