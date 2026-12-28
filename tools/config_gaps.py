#!/usr/bin/env python3
"""List features that some nuvi launcher builds have and others lack.

usage: config_gaps.py        gaps without a known reason; exit code 1 if any
       config_gaps.py -a     also the known ones, with the reason

Reads the defconfigs with their shared files (nuttx/boards/arm/common/nuvi).
Only looks at switches (=y) and at values that differ; chip drivers are left out.
A gap that is right, or accepted for now, gets a line in KNOWN."""
import fnmatch, pathlib, re, sys

ARM = pathlib.Path(__file__).resolve().parent.parent / "nuttx/boards/arm"
UNITS = {"1390": "sta206x/nuvi1390/configs/home", "52": "mt3351/nuvi52/configs/usbdrive",
         "350": "omap16xx/nuvi350/configs/home", "200": "omap16xx/nuvi200/configs/home"}
SKIP = "ARCH ARCH_* STA206X_* MT3351_* OMAP16XX_* RAM_* START_* BOARD_LOOPSPERMSEC".split()

# pattern(s): (kind, reason).  "todo" = should be closed some day.
KNOWN = {
    "EXAMPLES_NUVIBT NET_SLIP_NINTERFACES NETDB_DNSCLIENT_NAMESIZE": ("hardware", "Bluetooth, 1390 only"),
    "IOB_*": ("hardware", "RAM size"),
    "CDCACM* COMPOSITE_* USBDEV_COMPOSITE USBMSC_COMPOSITE NSH_USBCONSOLE NUVI52_USBNET DEV_CONSOLE NSH_DISABLE_VCONFIG":
        ("hardware", "the 52 has a USB interface per function"),
    "USBMSC*": ("todo", "USB drive mode on the 350 and 200"),
    "NETUTILS_DROPBEAR* CRYPTO* PSEUDOTERM DEV_URANDOM* FSUTILS_PASSWD* ALLOW_MIT_COMPONENTS LIBC_GAISTRERROR*":
        ("todo", "SSH, 1390 only so far"),
    "PATH_INITIAL": ("hardware", "GARMIN drive or SD card"),
    "RTC*": ("hardware", "all have a clock; on the 350 and 200 the driver selects these"),
    "LV_FONT_*": ("hardware", "screen size"),
    "SYSTEM_NTPC NETUTILS_NTPCLIENT_STACKSIZE": ("todo", "ntpc command, 1390 only; the launcher sets the clock itself"),
    "EXAMPLES_NUVIHOME_* LIBC_HOSTNAME DEBUG_INFO LV_BUILD_EXAMPLES *_STACKSIZE":
        ("choice", "set per device"),
    "BOARDCTL_POWEROFF BOARD_ASSERT_RESET_VALUE": ("hardware", "the 1390 restarts and switches off through its PMIC"),
    "EXAMPLES_TOUCHSCREEN": ("choice", "test program; 350 and 200 have tscal"),
}

def load(path, top):
    out = {}
    for l in path.read_text().split("\n"):
        if m := re.match(r'#include "(.+)"', l): out.update(load(top / m[1], top))
        elif m := re.match(r"CONFIG_(\w+)=(.*)", l): out[m[1]] = m[2]
        elif m := re.match(r"# CONFIG_(\w+) is not set", l): out[m[1]] = "n"
    return out

def hit(name, patterns): return any(fnmatch.fnmatchcase(name, p) for p in patterns)

def main():
    cfg = {u: load(ARM / d / "defconfig", ARM / d) for u, d in UNITS.items()}
    known, new = {}, []
    for k in sorted(set().union(*cfg.values())):
        v = {u: c.get(k, "-") for u, c in cfg.items()}
        if len(set(v.values())) == 1 or hit(k, SKIP): continue
        why = next((r for p, r in KNOWN.items() if hit(k, p.split())), None)
        if why: known.setdefault(why, []).append(k)
        else: new.append(f"  {k:36}" + "".join(f"{u}: {x:<12}" for u, x in v.items()))
    if "-a" in sys.argv[1:]:
        for (kind, why), ks in sorted(known.items()): print(f"{kind}: {why}\n  {' '.join(ks)}")
    print(f"{len(new)} unexplained differences" + (":" if new else ""))
    print("\n".join(new))
    return bool(new)

if __name__ == "__main__": sys.exit(main())
