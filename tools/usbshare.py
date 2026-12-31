"""Who may use the USB cable of a nuvi: the internet service (usbnet_service.py) gives it up while a tool runs.
Tools call hold() before they open the device; it lasts until they exit."""
import atexit, fcntl, glob, os, time

DIR = f"/run/user/{os.getuid()}" if os.path.isdir(f"/run/user/{os.getuid()}") else f"/tmp/nuvi-usb-{os.getuid()}"
WANT, BUSY = f"{DIR}/nuvi-usb.want.", f"{DIR}/nuvi-usb.busy"


def _busy():
    os.makedirs(DIR, mode=0o700, exist_ok=True)
    return os.open(BUSY, os.O_RDWR | os.O_CREAT, 0o600)


def hold(wait=5.0):
    """Tool side: ask for the cable, and wait until the service has let go."""
    fd, mine = _busy(), WANT + str(os.getpid())
    if not os.path.exists(mine):
        open(mine, "w").close()
        atexit.register(lambda: os.path.exists(mine) and os.unlink(mine))
    end = time.monotonic() + wait
    while True:
        try:
            fcntl.flock(fd, fcntl.LOCK_SH | fcntl.LOCK_NB)
            break
        except BlockingIOError:
            if time.monotonic() > end:
                print("the nuvi internet service does not let go of USB (systemctl --user stop nuvi-usbnet)")
                break
            time.sleep(0.02)
    os.close(fd)


def wanted():
    """Service side: does a running tool want the cable?  Forgets tools that died."""
    found = False
    for f in glob.glob(WANT + "*"):
        try:
            os.kill(int(f.rsplit(".", 1)[1]), 0)
            found = True
        except ProcessLookupError:
            try: os.unlink(f)
            except FileNotFoundError: pass
        except (ValueError, PermissionError):
            pass
    return found


class Cable:
    """Service side: the lock is taken first and wanted() asked after that, so a tool is never overlooked."""
    def __init__(self): self.fd = _busy()
    def take(self):
        try: fcntl.flock(self.fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError: return False
        if wanted():
            self.free()
            return False
        return True
    def free(self): fcntl.flock(self.fd, fcntl.LOCK_UN)
