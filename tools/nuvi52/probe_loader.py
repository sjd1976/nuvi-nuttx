#!/usr/bin/env python3
"""Read-only probe of the Garmin nuvi 52 preboot loader (091e:0003).

Sends only read-only queries:
  1. Start Session   (type 0,  id 5)    -> expect Session Started (id 6) + unit ID
  2. Product Request (type 20, id 254)  -> expect Product Data (id 255), etc.
  3. Command 0x97    (type 20, id 10, data u16 0x97) -> expect 0xf7 software inventory
     (skip with --no-inventory). From static RE of boot.bin image B; read-only.
No writes, erases, or uploads. Every packet in/out is logged as raw hex.

Usage: run it, then do the corner-hold connect. Waits up to --wait seconds.
"""
import os
import argparse, struct, sys, time, datetime, pathlib
import usb.core, usb.util
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

VID, PID = 0x091E, 0x0003
EP_OUT, EP_INT, EP_BULK_IN = 0x01, 0x82, 0x83

LOG = []
def log(msg):
    line = f"{time.monotonic():10.3f}  {msg}"
    print(line, flush=True); LOG.append(line)

def pkt(ptype, pid, data=b""):
    return struct.pack("<B3xH2xI", ptype, pid, len(data)) + data

def parse(buf):
    """Split a buffer into Garmin packets; returns list of (type, id, data)."""
    out, off = [], 0
    while off + 12 <= len(buf):
        t, i, n = struct.unpack_from("<B3xH2xI", buf, off)
        out.append((t, i, bytes(buf[off + 12: off + 12 + n])))
        off += 12 + n
    return out

def describe(t, i, d):
    s = f"type={t} id={i} len={len(d)} data={d.hex()}"
    if t == 0 and i == 6 and len(d) >= 4:
        s += f"  [Session Started, unit_id={struct.unpack_from('<I', d)[0]}]"
    elif t == 0 and i == 2:
        s += "  [Data Available]"
    elif t == 20 and i == 255 and len(d) >= 4:
        prod, sw = struct.unpack_from("<Hh", d)
        strs = [x.decode("latin-1") for x in d[4:].split(b"\0") if x]
        s += f"  [Product Data: product_id={prod} sw_version={sw/100:.2f} strings={strs}]"
    elif t == 20 and i == 253:
        recs = [(chr(d[k]), struct.unpack_from('<H', d, k + 1)[0]) for k in range(0, len(d) - 2, 3)]
        s += "  [Protocol Array: " + " ".join(f"{c}{n:03d}" for c, n in recs) + "]"
    elif t == 20 and i == 0xf7:
        import re
        strs = [x.decode("latin-1") for x in re.findall(rb"[ -~\xa0-\xff]{4,}", d)]
        s += f"  [Software Inventory (0xf7): strings={strs}]"
    elif t == 20 and i == 74:
        s += f"  [Status 0x4a: {d.hex()}]"
    elif t == 20 and i == 248:
        strs = [x.decode("latin-1") for x in d.split(b"\0") if x]
        s += f"  [Ext Product Data: {strs}]"
    return s

class Gone(Exception):
    pass

def discover_endpoints(dev):
    ep_out = ep_int = ep_bulk_in = None
    intf = dev.get_active_configuration()[(0, 0)]
    for ep in intf:
        d = usb.util.endpoint_direction(ep.bEndpointAddress)
        t = usb.util.endpoint_type(ep.bmAttributes)
        if d == usb.util.ENDPOINT_OUT and t == usb.util.ENDPOINT_TYPE_BULK and ep_out is None:
            ep_out = ep.bEndpointAddress
        elif d == usb.util.ENDPOINT_IN and t == usb.util.ENDPOINT_TYPE_INTR and ep_int is None:
            ep_int = ep.bEndpointAddress
        elif d == usb.util.ENDPOINT_IN and t == usb.util.ENDPOINT_TYPE_BULK and ep_bulk_in is None:
            ep_bulk_in = ep.bEndpointAddress
    return (
        EP_OUT if ep_out is None else ep_out,
        EP_INT if ep_int is None else ep_int,
        EP_BULK_IN if ep_bulk_in is None else ep_bulk_in,
    )


def read_all(dev, ep_int, ep_bulk_in, seconds, idle=0.25):
    """Drain interrupt + bulk IN, logging every packet. Returns after `idle` seconds with
    no new data (once something has arrived) or after `seconds` total. The preboot loader
    only stays on the bus for a few seconds, so don't linger."""
    start = time.monotonic(); end = start + seconds; last = None
    while time.monotonic() < end:
        if last is not None and time.monotonic() - last > idle:
            return
        got = False
        for ep, size in ((ep_int, 64), (ep_bulk_in, 4096)):
            try:
                buf = dev.read(ep, size, timeout=50)
            except usb.core.USBTimeoutError:
                continue
            except usb.core.USBError as e:
                if e.errno == 19:
                    log("device disconnected"); raise Gone()
                log(f"IN  ep{ep:02x} error: {e}"); continue
            if len(buf) == 0:
                continue
            got = True; last = time.monotonic()
            log(f"IN  ep{ep:02x} raw={bytes(buf).hex()}")
            for p in parse(bytes(buf)):
                log(f"    {describe(*p)}")
        if not got:
            time.sleep(0.005)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--wait", type=float, default=120)
    ap.add_argument("--out", default=os.path.join(ROOT, 'captures'))
    ap.add_argument("--no-inventory", dest="inventory", action="store_false",
                    help="skip the read-only command 0x97 inventory query")
    a = ap.parse_args()

    log(f"waiting up to {a.wait:.0f}s for {VID:04x}:{PID:04x} ...")
    end = time.monotonic() + a.wait
    dev = None
    while time.monotonic() < end:
        dev = usb.core.find(idVendor=VID, idProduct=PID)
        if dev: break
        time.sleep(0.02)
    if not dev:
        log("device not seen"); return 1
    log(f"found bus {dev.bus} addr {dev.address}")

    try:
        if dev.is_kernel_driver_active(0):
            log("kernel driver active on if0 -> detaching")
            dev.detach_kernel_driver(0)
        usb.util.claim_interface(dev, 0)
        log("claimed interface 0")
        ep_out, ep_int, ep_bulk_in = discover_endpoints(dev)
        log(f"endpoints: out=0x{ep_out:02x} int=0x{ep_int:02x} bulk_in=0x{ep_bulk_in:02x}")

        queries = [("Start Session", pkt(0, 5))]
        if a.inventory:
            # Read-only: Command packet (id 10) with command 0x97 -> device replies 0xf7
            # software inventory.
            # Sent early: the loader leaves the bus ~3 s after connect.
            queries.append(("Command 0x97 (software inventory)", pkt(20, 10, struct.pack("<H", 0x97))))
        queries.append(("Product Request", pkt(20, 254)))
        for name, p in queries:
            log(f"OUT ep{ep_out:02x} {name}: {p.hex()}")
            dev.write(ep_out, p, timeout=500)
            read_all(dev, ep_int, ep_bulk_in, 1.0)
    except Gone:
        pass
    except usb.core.USBError as e:
        log(f"USB error: {e}")
        if e.errno == 13:
            log("permission denied -> udev rule for 091e not installed?")
    finally:
        try: usb.util.release_interface(dev, 0)
        except Exception: pass
        usb.util.dispose_resources(dev)

    ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
    pathlib.Path(a.out).mkdir(parents=True, exist_ok=True)
    path = pathlib.Path(a.out) / f"probe_{ts}.log"
    path.write_text("\n".join(LOG) + "\n")
    log(f"log saved -> {path}")
    return 0

if __name__ == "__main__":
    sys.exit(main())
