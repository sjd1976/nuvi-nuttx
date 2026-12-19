#!/usr/bin/env python3
"""nuvid - always-on console logger for NuttX on the nuvi 52.

Owns the USB console (device 1209:0001, NuttX 'o' packets on EP1 IN, raw input on
EP1 OUT) and appends EVERYTHING to captures/console.log, each line prefixed with
the host time.  Other tools talk to it over the Unix socket SOCK (see nuvi.py):

  send <text>     write text (a newline is added) to the device
  release         let go of the USB device (for nuvimon run/peek) until 'claim'
  claim           take it again
  status          'claimed'/'released'/'absent' + log size

Start:  tools/nuvi52/nuvid.py &        (one instance; stops with Ctrl-C / kill)
"""
import glob, os, select, socket, sys, termios, threading, time
import usb.core, usb.util

VID, PID, EP_IN, EP_OUT = 0x1209, 0x0001, 0x81, 0x01
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LOG = os.path.join(ROOT, 'captures', 'console.log')
SOCK = os.path.join(os.environ.get('XDG_RUNTIME_DIR') or '/tmp', 'nuvid.sock')

lock = threading.Lock()
state = {'dev': None, 'want': True, 'partial': b'', 'tty': None}


def log_write(data):
    if not data:
        return
    with open(LOG, 'ab') as f:
        buf = state['partial'] + data
        lines = buf.split(b'\n')
        state['partial'] = lines.pop()
        stamp = time.strftime('%H:%M:%S').encode()
        for l in lines:
            f.write(b'[' + stamp + b'] ' + l.rstrip(b'\r') + b'\n')
        if len(state['partial']) > 4000:            # flush very long lines
            f.write(b'[' + stamp + b'] ' + state['partial'] + b'\n')
            state['partial'] = b''


def find_acm():
    """/dev/ttyACMn of the NuttX composite device (USB 1209:0002), or None."""
    for t in sorted(glob.glob('/sys/class/tty/ttyACM*')):
        d = os.path.realpath(os.path.join(t, 'device'))
        for _ in range(4):
            d = os.path.dirname(d)
            try:
                v = open(os.path.join(d, 'idVendor')).read().strip()
                p = open(os.path.join(d, 'idProduct')).read().strip()
            except OSError:
                continue
            if (v, p) == ('1209', '0002'):
                return '/dev/' + os.path.basename(t)
            break
    return None


def open_tty(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    a = termios.tcgetattr(fd)
    a[0] = 0; a[1] = 0; a[3] = 0                     # raw
    a[2] |= termios.CLOCAL | termios.CREAD
    termios.tcsetattr(fd, termios.TCSANOW, a)
    os.write(fd, b'\n\n\n')                       # NSH USB console wakes on Enter
    return fd


def reader():
    while True:
        with lock:
            dev = state['dev']
            if dev is None and state['want']:
                dev = usb.core.find(idVendor=VID, idProduct=PID)
                if dev is not None:
                    try:
                        usb.util.claim_interface(dev, 0)
                        state['dev'] = dev
                        log_write(b'')
                    except Exception:
                        dev = None
        if dev is None:
            # NuttX composite device: CDC/ACM tty instead of 'o' packets
            if state['want']:
                if state['tty'] is None:
                    path = find_acm()
                    if path:
                        try:
                            state['tty'] = open_tty(path)
                            with lock:
                                log_write(b'')
                        except OSError:
                            state['tty'] = None
                fd = state['tty']               # 'release' may clear it
                if fd is not None:
                    try:
                        r, _, _ = select.select([fd], [], [], 0.1)
                        if r:
                            data = os.read(fd, 4096)
                            if not data:
                                raise OSError('eof')
                            with lock:
                                log_write(data.replace(b'\r', b''))
                    except (OSError, TypeError, ValueError):
                        try:
                            os.close(fd)
                        except OSError:
                            pass
                        if state['tty'] == fd:
                            state['tty'] = None
                        time.sleep(0.3)
                    continue
            time.sleep(0.3)
            continue
        try:
            buf = bytes(dev.read(EP_IN, 64 * 64, timeout=100))
        except usb.core.USBTimeoutError:
            continue
        except Exception:
            with lock:                                   # unplugged / reset
                try:
                    usb.util.dispose_resources(dev)
                except Exception:
                    pass
                state['dev'] = None
            time.sleep(0.3)
            continue
        out = b''
        for i in range(0, len(buf), 64):
            pk = buf[i:i + 64]
            if pk[:1] == b'o':
                out += pk[4:]
        with lock:
            log_write(out)


def handle(conn):
    req = conn.recv(4096).decode(errors='replace').rstrip('\n')
    cmd, _, arg = req.partition(' ')
    reply = 'ok'
    with lock:
        dev = state['dev']
        if cmd == 'send' and dev is None and state['tty'] is not None:
            try:
                os.write(state['tty'], (arg + '\n').encode())
            except OSError as e:
                reply = 'error: %s' % e
        elif cmd == 'send':
            if dev is None:
                reply = 'error: no device'
            else:
                data = (arg + '\n').encode()
                try:
                    for i in range(0, len(data), 64):
                        dev.write(EP_OUT, data[i:i + 64], timeout=1000)
                except Exception as e:
                    reply = 'error: %s' % e
        elif cmd == 'release':
            state['want'] = False
            if state['tty'] is not None:
                try:
                    os.close(state['tty'])
                except OSError:
                    pass
                state['tty'] = None
            if dev is not None:
                try:
                    usb.util.release_interface(dev, 0)
                    usb.util.dispose_resources(dev)
                except Exception:
                    pass
                state['dev'] = None
        elif cmd == 'claim':
            state['want'] = True
        elif cmd == 'status':
            st = 'claimed' if dev is not None else ('acm' if state['tty'] is not None else
                                                    ('released' if not state['want'] else 'absent'))
            reply = '%s %d' % (st, os.path.getsize(LOG) if os.path.exists(LOG) else 0)
        else:
            reply = 'error: unknown command'
    conn.sendall(reply.encode())
    conn.close()


def main():
    os.makedirs(os.path.dirname(LOG), exist_ok=True)
    if os.path.exists(SOCK):
        try:
            s = socket.socket(socket.AF_UNIX); s.connect(SOCK); s.close()
            sys.exit('nuvid: already running (%s)' % SOCK)
        except OSError:
            os.unlink(SOCK)
    srv = socket.socket(socket.AF_UNIX)
    srv.bind(SOCK)
    srv.listen(4)
    threading.Thread(target=reader, daemon=True).start()
    print('nuvid: logging to %s, socket %s' % (LOG, SOCK), flush=True)
    try:
        while True:
            c, _ = srv.accept()
            handle(c)
    finally:
        os.unlink(SOCK)


if __name__ == '__main__':
    main()
