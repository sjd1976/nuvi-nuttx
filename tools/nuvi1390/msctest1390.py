#!/usr/bin/env python3
"""User-level USB Mass Storage (Bulk-Only) tester for the nuvi 1390 drive mode.

SAFE by construction: every WRITE(10) writes back exactly the bytes just read from the same
sectors (idempotent), then reads them again and compares.  It never writes other data.  The
unit's own range check limits writes to the GARMIN partition anyway.

  tools/nuvi1390/msctest1390.py [--pid 0x0001] [--lba N] [--blocks B] [--count C] [--chunk K]
    reads C*B sectors starting at LBA N in K-sector commands, writes them back, verifies,
    and prints read/write throughput.  Default LBA = 1/2 of the disk (inside the FAT data area).

Needs access to the USB device node (udev rule for the VID:PID); detaches usb-storage itself.
"""
import argparse, struct, sys, time
import usb.core, usb.util

CBW_SIG, CSW_SIG = 0x43425355, 0x53425355


class Msc:
    def __init__(self, vid, pid, timeout_ms=20000):
        self.dev = usb.core.find(idVendor=vid, idProduct=pid)
        if self.dev is None:
            sys.exit(f"msctest: {vid:04x}:{pid:04x} not found")
        cfg = self.dev.get_active_configuration()
        self.intf = None
        for intf in cfg:
            if intf.bInterfaceClass == 8:
                self.intf = intf
                break
        if self.intf is None:
            sys.exit("msctest: no mass-storage interface")
        n = self.intf.bInterfaceNumber
        if self.dev.is_kernel_driver_active(n):
            self.dev.detach_kernel_driver(n)
        usb.util.claim_interface(self.dev, n)
        self.ep_out = usb.util.find_descriptor(self.intf, custom_match=lambda e:
                      usb.util.endpoint_direction(e.bEndpointAddress) == usb.util.ENDPOINT_OUT)
        self.ep_in = usb.util.find_descriptor(self.intf, custom_match=lambda e:
                     usb.util.endpoint_direction(e.bEndpointAddress) == usb.util.ENDPOINT_IN)
        self.tag = 1
        self.to = timeout_ms

    def cmd(self, cdb, data_len=0, data_in=True, data=None):
        flags = 0x80 if data_in else 0x00
        cbw = struct.pack("<IIIBBB", CBW_SIG, self.tag, data_len, flags, 0, len(cdb)) + \
            bytes(cdb).ljust(16, b"\0")
        self.ep_out.write(cbw, self.to)
        out = None
        if data_len:
            if data_in:
                out = bytes(self.ep_in.read(data_len, self.to))
            else:
                self.ep_out.write(data, self.to)
        csw = bytes(self.ep_in.read(13, self.to))
        sig, tag, residue, status = struct.unpack("<IIIB", csw)
        if sig != CSW_SIG or tag != self.tag:
            raise RuntimeError(f"bad CSW {csw.hex()}")
        self.tag += 1
        if status != 0:
            raise RuntimeError(f"command {cdb[0]:02x} failed, status {status}, residue {residue}")
        return out

    def capacity(self):
        d = self.cmd([0x25] + [0] * 9, 8)
        last, bs = struct.unpack(">II", d)
        return last + 1, bs

    def read(self, lba, n):
        return self.cmd([0x28, 0] + list(struct.pack(">I", lba)) + [0] + list(struct.pack(">H", n)) + [0],
                        n * 512)

    def write(self, lba, data):
        n = len(data) // 512
        self.cmd([0x2a, 0] + list(struct.pack(">I", lba)) + [0] + list(struct.pack(">H", n)) + [0],
                 len(data), data_in=False, data=data)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--vid", type=lambda s: int(s, 0), default=0x1209)
    ap.add_argument("--pid", type=lambda s: int(s, 0), default=0x0003)
    ap.add_argument("--lba", type=int, default=-1)
    ap.add_argument("--chunk", type=int, default=64, help="sectors per SCSI command")
    ap.add_argument("--count", type=int, default=16, help="number of commands")
    ap.add_argument("--readonly", action="store_true")
    ap.add_argument("--eject", action="store_true",
                    help="only send SCSI eject (START STOP UNIT LoEj): the unit takes the drive back")
    a = ap.parse_args()
    m = Msc(a.vid, a.pid)
    if a.eject:
        m.cmd([0x1b, 0, 0, 0, 0x02, 0])          # START STOP UNIT: LoEj=1, Start=0
        print("msctest: eject sent")
        return
    m.cmd([0x00] + [0] * 5)                      # TEST UNIT READY
    nblk, bs = m.capacity()
    assert bs == 512, bs
    lba = a.lba if a.lba >= 0 else nblk // 2
    total = a.chunk * a.count
    assert lba + total <= nblk
    print(f"msctest: {nblk} sectors; area {lba}..{lba + total - 1}, {a.chunk}-sector commands")
    t0 = time.time()
    data = [m.read(lba + i * a.chunk, a.chunk) for i in range(a.count)]
    tr = time.time() - t0
    print(f"read  {total * 512 / 1024:.0f} KB in {tr:.2f} s = {total * 512 / tr / 1e6:.3f} MB/s")
    if a.readonly:
        return
    t0 = time.time()
    for i in range(a.count):
        m.write(lba + i * a.chunk, data[i])       # identical bytes back
        print(f"  wrote cmd {i + 1}/{a.count}", end="\r", flush=True)
    tw = time.time() - t0
    print(f"write {total * 512 / 1024:.0f} KB in {tw:.2f} s = {total * 512 / tw / 1e6:.3f} MB/s")
    bad = sum(m.read(lba + i * a.chunk, a.chunk) != data[i] for i in range(a.count))
    print("verify:", "OK" if bad == 0 else f"{bad} commands differ!")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
