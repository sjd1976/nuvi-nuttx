#!/usr/bin/env python3
"""Internet for every nuvi on this PC's USB cable, for as long as it runs: 52, 1390, 350, 200, several at once, no root.
  usbnet_service.py              run it here (Ctrl-C ends it)
  usbnet_service.py install      start it now and at every login (systemd user service nuvi-usbnet)
  usbnet_service.py uninstall
It talks only to a nuvi that runs NuttX and asks for the network, never to the boot menu, the USB monitor or Garmin's software.
The nuvi tools (nuvimon.py, updates ...) get the cable whenever they need it (usbshare.py).  Console text is not kept."""
import os, pathlib, subprocess, sys, threading, time

HERE = pathlib.Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE / "nuvi1390")]
import btslip_proxy as bp, usbshare

VID, PIDS = 0x1209, (0x0002, 0x0004)
UNIT = pathlib.Path.home() / ".config/systemd/user/nuvi-usbnet.service"


class Link(bp.UsbLink):
    """1390, 350, 200: the console's interface.  52: its own vendor interface beside the serial port and the drive."""
    def __init__(self, dev):
        import usb.core, usb.util
        self.usb, self.dev = usb, dev
        itf = next((i for i in dev.get_active_configuration() if i.bInterfaceClass == 0xFF), None)
        if itf is None: raise LookupError("no network interface")
        self.num = itf.bInterfaceNumber
        eps = [e.bEndpointAddress for e in itf]
        self.ep_in, self.ep_out = next(e for e in eps if e & 0x80), next(e for e in eps if not e & 0x80)
        usb.util.claim_interface(dev, self.num)
        self.tx_buf, self.seen, self.data, self.last_tx, self.up = bytearray(), 0.0, 0.0, 0.0, False

    def read(self):
        out = bytearray()
        for _ in range(32):
            try: p = bytes(self.dev.read(self.ep_in, 64, timeout=2 if time.monotonic() - self.data < 2 else 30))
            except self.usb.core.USBTimeoutError: break
            if len(p) >= 4 and p[0] == 0x6E and p[1] == len(p) - 4:
                self.seen = time.monotonic()
                if p[1]: self.data = self.seen
                out += p[4:]
        if usbshare.wanted(): raise InterruptedError("a tool needs the cable")
        up = time.monotonic() - self.seen < 3
        if up != self.up:
            self.up = up
            print(f"{name(self.dev)}: internet {'on' if up else 'off'}", flush=True)
        return bytes(out)

    def flush(self, now):
        if now - self.seen > self.ALIVE_SEC:
            self.tx_buf.clear()
            return 0.0
        for _ in range(16):
            if not self.tx_buf and now - self.last_tx < self.BEAT_SEC: break
            chunk = bytes(self.tx_buf[:60])
            try: self.dev.write(self.ep_out, bytes((0xF5, len(chunk), 1, 0x5A)) + chunk, timeout=1000)
            except self.usb.core.USBTimeoutError: return 0.01
            except self.usb.core.USBError: return 0.0          # unplugged: read() reports it
            del self.tx_buf[:len(chunk)]
            self.last_tx = now
        return 0.001 if self.tx_buf else 0.0


def name(dev): return f"nuvi on USB {dev.bus}-{dev.address}"


def serve(dev):
    try:
        link = Link(dev)
        proxy = bp.SlipProxy(link, "10.0.1.1", "10.0.1.2", None, False, False, dns_server=bp.detect_system_dns())
        proxy.run()
    except Exception as e:
        if not usbshare.wanted(): print(f"{name(dev)}: {type(e).__name__}: {e}", flush=True)
        import usb.util
        usb.util.dispose_resources(dev)


def run():
    import usb.core
    cable, active, retry = usbshare.Cable(), {}, {}
    print("nuvi internet service: waiting for a nuvi", flush=True)
    while True:
        active = {k: t for k, t in active.items() if t.is_alive()}
        if not active: cable.free()
        if not usbshare.wanted():
            for pid in PIDS:
                for dev in usb.core.find(find_all=True, idVendor=VID, idProduct=pid):
                    k = (dev.bus, dev.address)
                    if k in active or time.monotonic() < retry.get(k, 0): continue
                    if not active and not cable.take(): break
                    retry[k] = time.monotonic() + 3
                    active[k] = threading.Thread(target=serve, args=(dev,), daemon=True)
                    active[k].start()
            if not active: cable.free()
        time.sleep(0.05 if usbshare.wanted() else 1)


def install():
    UNIT.parent.mkdir(parents=True, exist_ok=True)
    UNIT.write_text(f"[Unit]\nDescription=Internet for nuvi navigators on USB\n\n[Service]\nExecStart={sys.executable} -u {HERE / 'usbnet_service.py'}\n"
                    "Restart=always\nRestartSec=5\nNice=5\n\n[Install]\nWantedBy=default.target\n")
    for c in (["daemon-reload"], ["enable", "nuvi-usbnet"], ["restart", "nuvi-usbnet"]): subprocess.run(["systemctl", "--user", *c], check=True)
    print("installed and running; log: journalctl --user -u nuvi-usbnet")


def uninstall():
    subprocess.run(["systemctl", "--user", "disable", "--now", "nuvi-usbnet"])
    UNIT.unlink(missing_ok=True)
    subprocess.run(["systemctl", "--user", "daemon-reload"])


if __name__ == "__main__":
    a = sys.argv[1:]
    if a == ["install"]: install()
    elif a == ["uninstall"]: uninstall()
    elif a: sys.exit(__doc__)
    else:
        try: run()
        except KeyboardInterrupt: pass
