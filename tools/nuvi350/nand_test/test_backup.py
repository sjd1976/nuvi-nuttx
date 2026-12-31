#!/usr/bin/env python3
"""backup200.py against a simulated unit: fake USB, the real nandprobe.c on the simulated chip.  test_backup.py LIB DIR"""
import contextlib, ctypes, hashlib, importlib.util, io, os, pathlib, random, struct, sys, types, zlib
import lz4.block

lib, tmp = ctypes.CDLL(sys.argv[1]), pathlib.Path(sys.argv[2])
CB = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_int)
rnd = random.Random(3)


class USBTimeoutError(Exception): pass


core = types.ModuleType("usb.core"); util = types.ModuleType("usb.util"); usb = types.ModuleType("usb")
core.USBTimeoutError = USBTimeoutError; core.USBError = Exception; util.claim_interface = lambda *a: None
units = []
core.find = lambda find_all=False, idVendor=0, idProduct=0: iter([u for u in units if u.pid == idProduct]) if find_all else next((u for u in units if u.pid == idProduct), None)
usb.core, usb.util = core, util
sys.modules.update({"usb": usb, "usb.core": core, "usb.util": util})
here = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("backup200", here.parent / "backup200.py")
b = importlib.util.module_from_spec(spec); spec.loader.exec_module(b)


class Unit:
    """The monitor's commands as in baremetal/nuvi350/monitor/main.c, RAM = this process's"""
    def __init__(s, ver=b"nuvi200 d3 (dual-boot NAND, stream L)", lcd=319, pid=4, fault=None):
        s.ver, s.lcd, s.pid, s.fault, s.q, s.load, s.runs, s.cmds = ver, lcd, pid, fault, [], None, 0, set()
    def read(s, ep, n, timeout=0):
        if not s.q: raise USBTimeoutError()
        if rnd.random() < 0.0005: return b"h\0\0\0\0\0\0\0"
        return s.q.pop(0)
    def ram(s, a, n): assert 0x10100000 <= a and a + n <= 0x11B00000; return ctypes.string_at(a, n)
    def write(s, ep, p, timeout=0):
        if s.load:
            a, n, head = s.load; assert len(p) == n; ctypes.memmove(a, bytes(p), n); s.load = None
            s.q.append(b"l\x80" + head + struct.pack("<II", n, zlib.crc32(p))); return
        c, head = chr(p[0]), bytes(p[2:4]); a, n = struct.unpack_from("<II", p, 4); s.cmds.add(c)
        if s.ver is None: return                                           # NuttX: a shell, no monitor
        if c == "V": s.q.append(b"v\0" + head + s.ver)
        elif c == "P": s.q.append(b"p\0" + head + struct.pack("<II", a, 0x31062400 | s.lcd if a == 0xFFFEC004 else 0))
        elif c == "C": s.q.append(b"c\0" + head + struct.pack("<II", a, zlib.crc32(s.ram(a, n))))
        elif c == "L": s.load = (a, n, head); s.q.append(b"l\0" + head + struct.pack("<I", a))
        elif c == "W": assert n <= 52; ctypes.memmove(a, bytes(p[12:]), n); s.q.append(b"w\0" + head + struct.pack("<I", a))
        elif c == "D":
            d = s.ram(a, n)
            if s.fault == "usb" and s.runs == 1 and a > 0x10300000: d = b"\0" + d[1:]; s.fault = None
            s.q += [b"d\0" + head + struct.pack("<I", a + o) + d[o:o + 56] for o in range(0, n, 56)]
            if s.fault == "lost" and a > 0x10300000: s.q.pop(5); s.fault = None
        elif c == "X":
            s.runs += 1; s.q.append(b"x\0" + head + bytes(4)); text = []
            if s.fault == "flip" and s.runs == 2: lib.probe_flip(0x35, 3, 1000)
            r = lib.probe_run(CB(lambda t, k: text.append(ctypes.string_at(t, k)))); t = b"".join(text)
            if s.fault == "chip": t = t.replace(b"ad dc", b"ec dc")
            if s.fault == "err": r = 4
            s.q += [b"o\0\0\0" + t[o:o + 60] for o in range(0, len(t), 60)] + [b"x\x80" + head + struct.pack("<I", r)]
        else: raise AssertionError(f"command {c} is not a read")


def image(hwid=660, body=300000):
    n = 0x10 + body
    return struct.pack("<4I", 0xEA000002, 0x10040000 + n + 4, 0x10040000 + n, 0x10040000 + n + 2) + rnd.randbytes(body) + struct.pack("<3H", hwid, 360, 0xA55A)
def slot(magic, raw):
    c = lz4.block.compress(raw, store_size=False)
    return struct.pack("<8sIIIIIII28s", magic, 1, 1, 0, len(raw), zlib.crc32(raw), len(c), zlib.crc32(c), b"t") + c
def dual(hwid=660):
    d = bytearray(b"\xff" * b.SIZE); m = image(hwid, 40000); d[:len(m)] = m
    for at, s in ((0x20000, slot(b"NV20NUTX", rnd.randbytes(900000))), (0x300000, slot(b"NV20GARM", stock))): d[at:at + len(s)] = s
    d[0x200000:0x210000] = rnd.randbytes(65536); return bytes(d)
def run(*a):
    out = io.StringIO(); sys.argv = ["backup200.py", *map(str, a)]; err = None
    with contextlib.redirect_stdout(out):
        try: b.main()
        except SystemExit as e: err = str(e.code)
    return err, out.getvalue()
def flash(d): assert lib.probe_init(); lib.probe_flash(0x17, d, len(d))
n = 0
def ok(c, *info):
    global n; n += 1
    if not c: print("FAILED", *info); sys.exit(1)


lib.probe_flash.argtypes = [ctypes.c_uint32, ctypes.c_char_p, ctypes.c_uint32]
stock = image(); stock += rnd.randbytes(2000000); stock += b"\x55" * (b.STOCK_LEN - len(stock)); b.STOCK_SHA = hashlib.sha256(stock).hexdigest()
full = stock + b"\xff" * (b.SIZE - len(stock)); two = dual(); f = tmp / "x.bin"
probe = tmp / "nandprobe.bin"; probe.write_bytes(b"code nandprobe (read-only)\n" + bytes(100))
P = ["--probe", probe]
for d in (full, two):
    f.unlink(missing_ok=True); flash(d); u = Unit(); units[:] = [u]; e, t = run("read", f, *P)
    ok(e is None and f.read_bytes() == d and hashlib.sha256(d).hexdigest() in t and u.runs == 2, e, t); ok(u.cmds <= set("VPLCWXD"))
    ok(run("read", f, *P)[0].endswith("not overwritten")); ok(run("check", f)[0] is None); units[:] = [Unit()]; ok(run("compare", f, *P)[0] is None)
s = bytearray(two); s[0x200005] ^= 1; flash(bytes(s)); units[:] = [Unit()]; e, t = run("compare", f, *P); ok(e is None and "only the settings" in t, e, t)
s = bytearray(two); s[0x300005] ^= 1; flash(bytes(s)); units[:] = [Unit()]; e, t = run("compare", f, *P); ok("NOT GOOD" in e and "slot B (Garmin): 1 of 31" in t, e, t)
# refusals: no file is made
f.unlink(); flash(two)
for want, us in (("not a nuvi 200", [Unit(ver=b"nuvi350 p4 (RAM only, stream L, SD boot)")]), ("screen", [Unit(lcd=239)]), ("no monitor", [Unit(ver=None)]), ("0 units", []), ("0 units", [Unit(pid=2)]),
                 ("2 units", [Unit(), Unit()]), ("differ", [Unit(fault="flip")]), ("USB", [Unit(fault="usb")]), ("missing or wrong", [Unit(fault="lost")]), ("flash chip", [Unit(fault="chip")]), ("read errors", [Unit(fault="err")])):
    flash(two); units[:] = us; e, t = run("read", f, *P); ok(e and want in e and not f.exists(), want, e, t)
flash(dual(476)); units[:] = [Unit()]; e, t = run("read", f, *P); ok("not for the nuvi 200" in e and not f.exists(), e)
s = bytearray(two); s[0x20100] ^= 4; flash(bytes(s)); units[:] = [Unit()]; e, t = run("read", f, *P); ok("true copy" in e and f.read_bytes() == bytes(s), e)
(tmp / "bad.bin").write_bytes(b"x" * 5000); units[:] = [Unit()]; ok("not the read-only" in run("read", tmp / "y.bin", "--probe", tmp / "bad.bin")[0])
for at in (0, 4, 0x20000, 0x20050, 0x300000, 0x300020, 0x500000):
    s = bytearray(two); s[at] ^= 1; f.write_bytes(s); ok("NOT GOOD" in (run("check", f)[0] or ""), hex(at))
f.write_bytes(two[:-1]); ok("NOT GOOD" in run("check", f)[0]); ok(lib.probe_writes() == 0); f.unlink()
print(f"  {n} checks, no flash command except reads\nbackup: OK")
