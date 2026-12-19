#!/usr/bin/env python3
"""nuvi - drive NuttX on the nuvi 52 through the nuvid logger (tools/nuvi52/nuvid.py).

  nuvi.py sh "CMD" [-w SECS]     run a shell command, print its new console output
                                 (waits for the next 'nsh>' prompt, max SECS = 10)
  nuvi.py tap X Y [MS]           injected touch tap      (/dev/tsinject)
  nuvi.py swipe X1 Y1 X2 Y2 [MS] injected swipe
  nuvi.py snap OUT.png           screenshot of the running UI
  nuvi.py prof [SECS]            CPU profile of the last SECS, with function names
  nuvi.py log [N]                last N lines of captures/console.log (default 40)
  nuvi.py run IMG [CMD...]       upload + start a NuttX image (via nuvimon), then
                                 send CMDs (e.g. "home &")
  nuvi.py reboot                 'reboot' and wait for the monitor
  nuvi.py settime                set the RTC to UTC from this PC and store the
                                 PC's UTC offset in /mnt/garmin/utcoff (the
                                 launcher moves it into its settings)
  nuvi.py stage FILE.nvu [--as NAME] [--force]
                                 copy an update file (tools/mkupdate.py) to the
                                 GARMIN drive as NAME (default nuvi52_update.nvu)
                                 through USB-drive mode, then let the unit check
                                 it (home fwu check).  --force: skip the PC-side
                                 validity check (for broken test files)
  nuvi.py fwu status|check|test|install [FILE]
                                 run 'home fwu ...' on the unit (install = REAL
                                 self-update of region 0x0e)
"""
import os, re, socket, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LOG = os.path.join(ROOT, 'captures', 'console.log')
SOCK = os.path.join(os.environ.get('XDG_RUNTIME_DIR') or '/tmp', 'nuvid.sock')


def req(text):
    s = socket.socket(socket.AF_UNIX)
    try:
        s.connect(SOCK)
    except OSError:
        sys.exit('nuvi: nuvid is not running (start tools/nuvi52/nuvid.py &)')
    s.sendall(text.encode())
    r = s.recv(4096).decode()
    s.close()
    return r


def logsize():
    return os.path.getsize(LOG) if os.path.exists(LOG) else 0


def read_from(off):
    with open(LOG, 'rb') as f:
        f.seek(off)
        return f.read().decode(errors='replace')


def strip_stamps(t):
    return '\n'.join(re.sub(r'^\[\d\d:\d\d:\d\d\] ', '', l) for l in t.split('\n'))


def sh(cmd, wait=10.0, quiet_prompt=True):
    off = logsize()
    r = req('send ' + cmd)
    if r != 'ok':
        sys.exit('nuvi: ' + r)
    end = time.time() + wait
    out = ''
    while time.time() < end:
        time.sleep(0.2)
        out = strip_stamps(read_from(off))
        # done when a prompt appears after the echo of our command
        if out.count('nsh>') >= 1 and time.time() > end - wait + 0.6:
            break
    return out


def sh_until(cmd, pattern, wait):
    """Run cmd and wait (max wait s) until its output matches pattern."""
    off = logsize()
    r = req('send ' + cmd)
    if r != 'ok':
        sys.exit('nuvi: ' + r)
    end = time.time() + wait
    out = ''
    while time.time() < end:
        time.sleep(0.5)
        out = strip_stamps(read_from(off))
        if re.search(pattern, out):
            time.sleep(0.5)
            return strip_stamps(read_from(off))
    return out + '\nnuvi: (timed out after %d s)\n' % wait


GARMIN_DEV = '/dev/disk/by-id/usb-nuvi52_nuvi52_NuttX_0101-0:1'   # LUN 1
GARMIN_MNT = '/mnt/nuvi52'
# One-time host setup (root), so that staging needs no password:
#   sudo mkdir -p /mnt/nuvi52
#   echo '/dev/disk/by-id/usb-nuvi52_nuvi52_NuttX_0101-0:1 /mnt/nuvi52 vfat
#         user,noauto,nodev,nosuid,noexec,uid=1000,gid=1000 0 0' | sudo tee -a /etc/fstab


def _wait_rw(dev, secs=20):
    """Wait until the host sees the GARMIN LUN writable."""
    end = time.time() + secs
    while time.time() < end:
        if os.path.exists(dev):
            name = os.path.basename(os.path.realpath(dev))
            try:
                if open('/sys/block/%s/ro' % name).read().strip() == '0':
                    return True
            except OSError:
                pass
            subprocess.run(['blockdev', '--rereadpt', dev], stderr=subprocess.DEVNULL)
        time.sleep(1)
    return False


def stage(src, name, force):
    sys.path.insert(0, os.path.join(ROOT, 'tools'))
    import mkupdate
    data = open(src, 'rb').read()
    info = mkupdate.info(data)
    print('nuvi: %s: %s' % (src, info))
    if not info.endswith('OK') and not force:
        sys.exit('nuvi: not a valid update file (use --force for test files)')
    out = sh('echo 1 > /dev/usbdrive', 6)
    st = sh('cat /dev/usbdrive', 3)
    if not re.search(r'(^|\[K)1 [01]\s*$', st.replace('\r', ''), re.M):
        sys.exit('nuvi: the unit did not enter USB-drive mode:\n' + out + st)
    mnt = None
    try:
        if not _wait_rw(GARMIN_DEV):
            sys.exit('nuvi: GARMIN drive not writable on the PC')
        if GARMIN_MNT not in open('/etc/fstab').read():
            sys.exit('nuvi: no /etc/fstab entry for %s (see the setup note in nuvi.py)'
                     % GARMIN_MNT)
        r = subprocess.run(['mount', GARMIN_MNT], capture_output=True, text=True)
        if r.returncode != 0:
            sys.exit('nuvi: mount failed: ' + r.stdout + r.stderr)
        mnt = GARMIN_MNT
        tmp = os.path.join(mnt, name + '.tmp')
        with open(tmp, 'wb') as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, os.path.join(mnt, name))
        os.sync()
        print('nuvi: copied %d bytes to %s/%s' % (len(data), mnt, name))
    finally:
        if mnt:
            subprocess.run(['umount', GARMIN_MNT], capture_output=True)
        sh('echo 0 > /dev/usbdrive', 6)
    print(sh_until('home fwu check /mnt/garmin/' + name, r'fwu: check -> -?\d+\n.*\n', 60), end='')


def main():
    a = sys.argv[1:]
    if not a:
        print(__doc__); return
    op = a[0]
    if op == 'sh':
        wait = float(a[a.index('-w') + 1]) if '-w' in a else 10.0
        print(sh(a[1], wait), end='')
    elif op == 'tap':
        sh('echo t %s > /dev/tsinject' % ' '.join(a[1:]), 2)
    elif op == 'swipe':
        sh('echo s %s > /dev/tsinject' % ' '.join(a[1:]), 3)
    elif op == 'snap':
        out = a[1] if len(a) > 1 else os.path.join(ROOT, 'captures', 'dbg', 'snap.png')
        os.makedirs(os.path.dirname(os.path.abspath(out)) or '.', exist_ok=True)
        off = logsize()
        req('send snap')
        end = time.time() + 40
        while time.time() < end and 'SNAPEND' not in read_from(off):
            time.sleep(0.3)
        tmp = out + '.log'
        open(tmp, 'w').write(strip_stamps(read_from(off)))
        sys.path.insert(0, os.path.join(ROOT, 'tools', 'nuvi52'))
        import nuvisnap
        nuvisnap.decode(tmp).save(out)
        os.unlink(tmp)
        print('nuvi: screenshot', out)
    elif op == 'prof':
        secs = a[1] if len(a) > 1 else '5'
        t = sh('prof ' + secs, 5)
        tmp = os.path.join(ROOT, 'captures', 'dbg', 'prof.log')
        os.makedirs(os.path.dirname(tmp), exist_ok=True)
        os.makedirs(os.path.dirname(tmp), exist_ok=True)
        open(tmp, 'w').write(t)
        subprocess.run([os.path.join(ROOT, 'tools', 'nuvi52', 'nuviprof.py'), tmp])
    elif op == 'log':
        n = int(a[1]) if len(a) > 1 else 40
        print('\n'.join(read_from(0).split('\n')[-n - 1:]))
    elif op == 'run':
        req('release')
        time.sleep(0.5)
        subprocess.run(['timeout', '40', 'python3', os.path.join(ROOT, 'tools', 'nuvimon.py'),
                        'run', a[1], '--seconds', '1'], stdout=subprocess.DEVNULL)
        req('claim')
        time.sleep(4)
        for c in a[2:]:
            print(sh(c, 4), end='')
    elif op == 'settime':
        now = time.time()
        utc = time.gmtime(now + 1)
        off = time.localtime(now).tm_gmtoff // 60      # local - UTC, incl. DST
        print(sh(time.strftime('date -s "%b %d %H:%M:%S %Y"', utc), 3), end='')
        print(sh('echo %d > /mnt/garmin/utcoff' % off, 2), end='')
        print(sh('date', 2), end='')
        print('nuvi: RTC set to UTC, local offset %+d min' % off)
    elif op == 'stage':
        name = a[a.index('--as') + 1] if '--as' in a else 'nuvi52_update.nvu'
        stage(a[1], name, '--force' in a)
    elif op == 'fwu':
        what = a[1] if len(a) > 1 else 'status'
        pat = r'state=.*\n' if what == 'status' else r'fwu: %s -> -?\d+\n.*\n' % what
        print(sh_until('home fwu ' + ' '.join(a[1:]), pat, 300), end='')
    elif op == 'reboot':
        req('send reboot bootloader')   # stay in the monitor (v10 autoboot)
        time.sleep(3)
        print('nuvi: rebooted (monitor)')
    else:
        print(__doc__)


if __name__ == '__main__':
    main()
