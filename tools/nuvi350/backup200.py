#!/usr/bin/env python3
"""Back up region 0x0e (NAND blocks 0x17..0x4d) of a nuvi 200, and check such a backup.

  backup200.py read OUT.bin        read the region twice over USB, compare, check, write OUT.bin (must not exist)
  backup200.py compare FILE.bin    read the unit twice and compare it with an earlier backup; writes nothing
  backup200.py check FILE.bin      check a file only, no unit needed

read and compare need the unit in its start menu (or the SD card loader): nuvimon.py --device 350 version answers with
"nuvi200 ...".  From NuttX: `reboot`.  They load baremetal/nuvi350/ramprog/nandprobe.bin into RAM and run it there;
that program has only read commands for the flash, and nothing else is written.  About a minute.
The data is copied as it is in the flash, without error correction and without the spare bytes; the preboot loader
(flash_200.py) needs no more.  The file holds your settings: keep it private."""
import argparse, hashlib, os, pathlib, re, struct, sys, time, zlib

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))

FIRST, COUNT, BLK = 0x17, 55, 0x20000
SIZE = COUNT * BLK
HWID, VER, BASE = 660, 360, 0x10040000
STOCK_LEN = 5605280
STOCK_SHA = "d63ab99d296d780810b17822aea89e957a3a9b5ee35d2fc1666f5c2c7211e007"
NAND_ID = "ad dc 80 95 ad"
GEOMETRY = {"page_sz": 2048, "oob_sz": 64, "ppb": 64, "blk_sz": BLK}
PROG, CMD, BUFS = 0x10100000, 0x101FF000, (0x10200000, 0x10A00000)
LCD_TIMING0 = 0xFFFEC004
PARTS = [("start menu", 0x17, 0x17), ("slot A (NuttX)", 0x18, 0x26), ("settings", 0x27, 0x2E), ("slot B (Garmin)", 0x2F, 0x4D)]
PROBE = HERE.parent.parent / "baremetal/nuvi350/ramprog/nandprobe.bin"


def say(*a):
    print("backup200:", *a, flush=True)


# ---- a region image ----

def header(d):
    """Problem with the Garmin header at the start, or None"""
    w0, end, hwid, ver = struct.unpack_from("<4I", d)
    if w0 != 0xEA000002:
        return "does not start with a program for this unit"
    half = lambda p: struct.unpack_from("<H", d, p - BASE)[0] if 16 <= p - BASE <= len(d) - 2 else None
    if half(end) != 0xA55A:
        return "has no valid end mark"
    if half(hwid) != HWID:
        return f"is not for the nuvi 200 (HWID {half(hwid)}, expected {HWID})"
    if half(ver) != VER:
        return f"has software version {half(ver)}, expected {VER}"
    return None


def slot(d, at, end, magic):
    """(problem or None, unpacked data or None)"""
    mag, ver, flags, _, rawlen, rawcrc, clen, ccrc, _ = struct.unpack_from("<8sIIIIIII28s", d, at)
    if mag != magic:
        return "no header", None
    if ver != 1 or flags != 1 or not clen or at + 64 + clen > end:
        return "bad header", None
    comp = d[at + 64:at + 64 + clen]
    if zlib.crc32(comp) != ccrc:
        return "checksum wrong", None
    try:
        import lz4.block
    except ImportError:
        return None, None
    try:
        raw = lz4.block.decompress(comp, uncompressed_size=rawlen)
    except lz4.block.LZ4BlockError:
        return "does not unpack", None
    return (None, raw) if len(raw) == rawlen and zlib.crc32(raw) == rawcrc else ("unpacked checksum wrong", None)


def check(d):
    """Print what the image holds; True if it can restore the unit"""
    if len(d) != SIZE:
        say(f"wrong size {len(d)}, expected {SIZE}")
        return False
    bad = header(d)
    if bad:
        say("the image", bad)
        return False
    if hashlib.sha256(d[:STOCK_LEN]).hexdigest() == STOCK_SHA:
        say("content: Garmin 3.60 as delivered, complete")
        return True
    pa, _ = slot(d, 0x020000, 0x1E0000, b"NV20NUTX")
    pb, raw = slot(d, 0x300000, SIZE, b"NV20GARM")
    if pb == "no header":
        say("content: unknown (neither Garmin 3.60 nor the start menu with Garmin 3.60 in slot B)")
        return False
    if not pb and raw is not None and hashlib.sha256(raw).hexdigest() != STOCK_SHA:
        pb = "is not Garmin 3.60"
    say("content: start menu; slot A (NuttX):", pa or "OK", "; slot B (Garmin 3.60):", pb or ("OK" if raw is not None else "OK (python3-lz4 missing: not unpacked)"))
    return not pa and not pb


# ---- the unit ----

class Unit:
    MODEL, NAME, WIDTH = "nuvi 200", "nuvi200 ", 320     # backup350.py has its own

    def __init__(self):
        import usb.core
        import nuvimon
        self.usb = usb.core
        nuvimon.select_device("350")                 # the 200 has the same USB ID as the 350
        found = list(usb.core.find(find_all=True, idVendor=nuvimon.VID, idProduct=nuvimon.PID))
        if len(found) != 1:
            sys.exit(f"backup200: {len(found)} units with USB ID {nuvimon.VID:04x}:{nuvimon.PID:04x} found, need exactly one")
        self.ep_in, self.ep_out = nuvimon.EP_IN, nuvimon.EP_OUT
        self.m = nuvimon.Mon()
        ver = self.one("V", b"v", timeout=3)
        ver = ver[4:].split(b"\0")[0].decode("ascii", "replace") if ver else ""
        if not ver:
            sys.exit("backup200: no monitor answers. If NuttX is running, type `reboot` in its shell and try again in the start menu")
        if not ver.startswith(self.NAME):
            sys.exit(f"backup200: this is not a {self.MODEL} (monitor says {ver!r}). Nothing was read")
        p = self.one("P", b"p", LCD_TIMING0)
        if not p or p[1] or struct.unpack_from("<I", p, 8)[0] & 0x3FF != self.WIDTH - 1:
            sys.exit(f"backup200: this unit does not have the {self.MODEL}'s screen. Nothing was read")
        say("unit:", ver)

    def packets(self, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            try:
                p = bytes(self.m.dev.read(self.ep_in, 64, timeout=500))
            except self.usb.USBTimeoutError:
                continue
            if p[:1] != b"h":
                yield p

    def replies(self, seq, want, timeout):
        for p in self.packets(timeout):
            if len(p) >= 4 and p[:1] == want and struct.unpack_from("<H", p, 2)[0] == seq:
                yield p

    def one(self, cmd, want, addr=0, length=0, timeout=5.0):
        return next(self.replies(self.m.cmd(cmd, 0, addr, length), want, timeout), None)

    def crc(self, addr, n):
        p = self.one("C", b"c", addr, n, timeout=20)
        if not p or p[1]:
            sys.exit(f"backup200: no checksum from the unit for {addr:#x}")
        return struct.unpack_from("<I", p, 8)[0]

    def load(self, addr, data):
        seq = self.m.cmd("L", 0, addr, len(data))
        r = self.replies(seq, b"l", 10)
        p = next(r, None)
        if not p or p[1]:
            sys.exit("backup200: the monitor did not take the read program")
        self.m.dev.write(self.ep_out, data, timeout=10000)
        p = next(r, None)
        if not p or p[1] != 0x80 or self.crc(addr, len(data)) != zlib.crc32(data):
            sys.exit("backup200: loading the read program failed")

    def run(self, words):
        """Run the loaded program with a command block; (return value, its text)"""
        data = struct.pack(f"<{len(words)}I", *words)
        self.m.seq = (self.m.seq + 1) & 0xFFFF
        self.m.dev.write(self.ep_out, struct.pack("<BBHII", ord("W"), 0, self.m.seq, CMD, len(data)) + data, timeout=1000)
        p = next(self.replies(self.m.seq, b"w", 3), None)
        if not p or p[1]:
            sys.exit("backup200: the monitor refused the command block")
        seq, text = self.m.cmd("X", 0, PROG), ""
        for p in self.packets(120):
            if p[:1] == b"o":
                text += p[4:].decode("ascii", "replace")
            elif p[:1] == b"x" and struct.unpack_from("<H", p, 2)[0] == seq:
                if p[1] == 0x80:
                    return struct.unpack_from("<I", p, 4)[0], text
                if p[1]:
                    sys.exit(f"backup200: the read program was not started (status {p[1]})")
        sys.exit("backup200: the read program did not come back. Press RESET; nothing was written")

    def dump(self, addr, n):
        out = bytearray()
        while len(out) < n:
            k, got = min(n - len(out), 65536), 0
            seq = self.m.cmd("D", 4, addr + len(out), k)
            for p in self.replies(seq, b"d", 10):
                at = struct.unpack_from("<I", p, 4)[0]
                if p[1] or at != addr + len(out):
                    sys.exit("backup200: a USB packet is missing or wrong, try again")
                out += p[8:]
                got += len(p) - 8
                if got >= k:
                    break
            if got != k:
                sys.exit("backup200: the unit stopped sending, try again")
        return bytes(out)

    def region(self, buf, first=FIRST, count=COUNT, nand_id=NAND_ID, send=True):
        """count blocks from first, as they are in the flash; nand_id None = any chip with this geometry.
        send=False: only the CRC-32, worked out by the unit"""
        size = count * BLK
        ret, text = self.run([0x52454144, first, count, buf, 0])
        val = {k: int(v, 16) for k, v in re.findall(r"^(\w[\w ]*?) +([0-9a-f]{8})$", text, re.M)}
        ident = re.search(r"^die0 id: ((?:[0-9a-f]{2} ?){5})", text, re.M)
        self.nand_id = ident.group(1).strip() if ident else None
        if not ident or (nand_id and self.nand_id != nand_id) or any(val.get(k) != v for k, v in GEOMETRY.items()):
            sys.exit(f"backup200: the flash chip is not the one of the {self.MODEL} this was made for ({self.nand_id}). Nothing was saved")
        if ret or "dump ok" not in text or val.get("dump bytes") != size or val.get("dump errs") != 0:
            sys.exit(f"backup200: the unit reported read errors (result {ret}). Nothing was saved")
        crc = val.get("dump crc32")
        if self.crc(buf, size) != crc:
            sys.exit("backup200: the unit's memory changed after reading. Nothing was saved")
        if not send:
            return crc
        d = self.dump(buf, size)
        if zlib.crc32(d) != crc:
            sys.exit("backup200: damaged on the way over USB, try again")
        return d


def differences(a, b):
    out = []
    for name, lo, hi in PARTS:
        n = sum(a[(k - FIRST) * BLK:(k - FIRST + 1) * BLK] != b[(k - FIRST) * BLK:(k - FIRST + 1) * BLK] for k in range(lo, hi + 1))
        if n:
            out.append(f"{name}: {n} of {hi - lo + 1} blocks")
    return out


def read_unit(probe):
    try:
        prog = pathlib.Path(probe).read_bytes()
    except OSError:
        sys.exit(f"backup200: {probe} is missing: make -C baremetal/nuvi350/ramprog nandprobe.bin")
    if b"nandprobe (read-only)" not in prog:
        sys.exit(f"backup200: {probe} is not the read-only flash reader")
    u = Unit()
    u.load(PROG, prog)
    t, got = time.monotonic(), []
    for i, buf in enumerate(BUFS):
        got.append(u.region(buf))
        say(f"read {i + 1} of 2: {SIZE} bytes, sha256 {hashlib.sha256(got[-1]).hexdigest()}, {time.monotonic() - t:.0f} s")
    if got[0] != got[1]:
        sys.exit("backup200: the two reads differ (" + "; ".join(differences(*got)) + "). Nothing was saved")
    say("both reads are identical")
    return got[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("mode", choices=["read", "compare", "check"])
    ap.add_argument("file")
    ap.add_argument("--probe", default=PROBE, help=argparse.SUPPRESS)
    a = ap.parse_args()
    path = pathlib.Path(a.file)
    if a.mode == "read":
        if os.path.lexists(path):
            sys.exit(f"backup200: {path} exists already, not overwritten")
        if not path.absolute().parent.is_dir():
            sys.exit(f"backup200: folder {path.absolute().parent} does not exist")
        d = read_unit(a.probe)
        if header(d):
            sys.exit(f"backup200: the image {header(d)}. Nothing was saved")
        ok = check(d)
        with open(path, "xb") as f:
            f.write(d)
            f.flush()
            os.fsync(f.fileno())
        if path.read_bytes() != d:
            sys.exit(f"backup200: {path} reads back wrong, do not use it")
        say(f"saved {path}")
    else:
        d = path.read_bytes()
        ok = check(d)
        if a.mode == "compare" and len(d) == SIZE:
            diff = differences(d, read_unit(a.probe))
            say("unit and file:", "; ".join(diff) if diff else "identical", "differ" if diff else "")
            if any(not x.startswith("settings") for x in diff):
                ok = False
            elif diff:
                say("only the settings store changed, which is normal after using NuttX")
    say(f"sha256 {hashlib.sha256(d).hexdigest()}  {path}")
    if not ok:
        sys.exit("backup200: NOT GOOD, see above" + (" (the file is a true copy of the flash)" if a.mode == "read" else ""))
    say("OK")


if __name__ == "__main__":
    main()
