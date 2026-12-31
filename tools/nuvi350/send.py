#!/usr/bin/env python3
"""Copy files over USB to the SD card of a nuvi 350 or 200 that is running NuttX.
usage: send.py FILE /mnt/sd/NAME        one file
       send.py FILE... /mnt/sd/FOLDER/  several (the folder must exist)"""
import pathlib, struct, sys, time, zlib
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent))
import nuvimon as n, usb.util

def read_until(dev, words, secs):
    out, end = "", time.monotonic() + secs
    while time.monotonic() < end:
        try: b = bytes(dev.read(0x81, 64, timeout=200))
        except n.usb.core.USBTimeoutError: continue
        if b[:1] == b"o": out += b[4:].decode("latin-1")
        if any(w in out for w in words) and out.endswith(("\n", "> ", "\x1b[K")): return out
    return out

def send(dev, src, dst):
    data = pathlib.Path(src).read_bytes()
    if '"' in dst or len(dst) > 200: sys.exit(f"bad name: {dst}")
    for mark, name in ((b"NV530IMG", "NUTTX.IMG"), (b"NV200IMG", "NUVI200.IMG")):
        if (data[:8] == mark) != (pathlib.Path(dst).name.upper() == name): sys.exit(f"{src} and {dst} do not belong together")
    dev.write(1, f'recv "{dst}" {len(data)} {zlib.crc32(data):08x}\n'.encode(), timeout=2000)
    o = read_until(dev, ["READY", "FAILED", "not found"], 5)
    if "READY" not in o: sys.exit(f"{dst}: the nuvi did not accept it: {o.strip()[-200:]}")
    for i in range(0, len(data), 4096): dev.write(1, data[i:i + 4096], timeout=10000)
    o = read_until(dev, ["recv: OK", "FAILED"], 10 + len(data) / 500e3)
    line = next((l for l in o.splitlines() if "recv: " in l), "no answer")
    print(f"{dst}: {line}")
    return "OK" in line

def main(a):
    if len(a) < 2: sys.exit(__doc__)
    n.usbshare.hold()
    n.select_device("350")
    dev = n.usb.core.find(idVendor=n.VID, idProduct=n.PID) or sys.exit("no nuvi 350 or 200 on USB")
    usb.util.claim_interface(dev, 0)
    dev.write(1, b"\n", timeout=2000); read_until(dev, ["nsh>"], 2)
    ok = all([send(dev, f, a[-1] + pathlib.Path(f).name if a[-1].endswith("/") else a[-1]) for f in a[:-1]])
    usb.util.dispose_resources(dev)
    sys.exit(0 if ok else 1)

main(sys.argv[1:])
