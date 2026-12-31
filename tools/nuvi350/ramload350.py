#!/usr/bin/env python3
"""nuvi 350: start a program from RAM through Garmin's factory loader.  Writes no flash.

  ramload350.py PROGRAM.bin            checks the file, sends nothing
  ramload350.py PROGRAM.bin --live     waits for the factory loader, sends the program and starts it

This is the way back if region 0x0e is erased or damaged.  PROGRAM.bin is our start menu, dual350.bin (ldr.bin loads
too, but leaves the screen dark: it does not switch the display on after the factory loader), linked at 0x10040000, HWID 476.  Start the command first, then: hold the power button, press RESET (behind the antenna),
let go after about 5 seconds (well before 30).

On the 350 "region 0x0c" is RAM (tested on a unit).  ON ALL OTHER UNITS REGION 0x0c IS BOOT CODE.  So nothing is sent before the loader has said that it is
product 476 with software 6.20, the only version that was read."""
import argparse
import hashlib
import pathlib
import struct
import sys

import flash_200 as f

RAM_REGION = 0x0C
BASE, MAX_LEN = 0x10040000, 0x740000
IDENT = (476, 620)
CHUNK, SYNC = 256, 16


def check_program(d):
    if len(d) < 64 or len(d) > MAX_LEN:
        sys.exit(f"bad size {len(d)}")
    w0, end, hwid, ver = struct.unpack_from("<4I", d)
    end, hwid, ver = end - BASE, hwid - BASE, ver - BASE
    if w0 >> 24 != 0xEA or not all(0 <= x <= len(d) - 2 for x in (end, hwid, ver)):
        sys.exit("not a loader linked at 0x10040000")
    got = [struct.unpack_from("<H", d, x)[0] for x in (end, hwid, ver)]
    if got != [0xA55A, *IDENT]:
        sys.exit(f"header: end mark {got[0]:#x}, HWID {got[1]}, version {got[2]}; expected 0xa55a, 476, 620")


def send_program(io, d):
    """True = everything arrived and the start command is out."""
    io.send("Start Session", f.pkt(0, 5), True)
    io.read_packets(1.0)
    ident = io.product_id()
    if ident is None or tuple(ident) != IDENT:
        f.log(f"REFUSED: the loader reports {ident}, expected {IDENT}.  Nothing was sent.")
        return False
    f.log("identity OK: product 476, software 6.20")
    io.send("0x4b clear RAM", f.pkt(f.APP, f.PID_BEGIN, bytes([RAM_REGION])), True)
    ok, msg = f.check(io.wait_reply(f.PID_BEGIN, "0x4b", 20.0, True, need_status=True), "clear RAM")
    f.log(msg)
    if not ok:
        return False
    n = (len(d) + CHUNK - 1) // CHUNK
    for k in range(n):
        p = struct.pack("<I", k * CHUNK) + d[k * CHUNK:(k + 1) * CHUNK]
        io.send("data", f.pkt(f.APP, f.PID_DATA, p), False)
        code = io.wait_reply(f.PID_DATA, "0x24", 0, False, need_status=False)
        if code == 0 and ((k + 1) % SYNC == 0 or k == n - 1):
            code = io.sync(f"packet {k + 1}")
        if code != 0:
            f.log(f"ABORT at packet {k + 1} of {n}: status {code}.  The program was not started.")
            return False
    f.log(f"{len(d)} bytes arrived")
    io.send("0x2d start", f.pkt(f.APP, f.PID_END), True)
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("program")
    ap.add_argument("--live", action="store_true")
    ap.add_argument("--wait", type=float, default=300)
    a = ap.parse_args()
    d = pathlib.Path(a.program).read_bytes()
    check_program(d)
    d += b"\0" * (-len(d) % 4)
    print(f"{a.program}: {len(d)} bytes, sha256 {hashlib.sha256(d).hexdigest()}: OK")
    if not a.live:
        return
    f.MODEL, f.ENTER = "nuvi 350", "hold the power button, press RESET, let go after about 5 s"
    io = f.Live(a.wait)
    try:
        ok = send_program(io, d)
    finally:
        io.close()
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
