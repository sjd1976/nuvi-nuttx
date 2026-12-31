#!/usr/bin/env python3
"""In-OS update of NuttX (slot A, phys 0x1c..0x2a) on a dual-boot Garmin nuvi 350.  The code is in nuvupdate200.py.

  nuvupdate350.py nuttx.bin                                                          check only, writes nothing
  nuvupdate350.py nuttx.bin --install --expect-sha256 SHA --confirm write [--reboot]"""
import nuvupdate200 as n

n.__doc__ = __doc__
n.UNIT, n.MAGIC_OS, n.SLOT_A_BLK = "350", b"NV35NUTX", 0x1C

if __name__ == "__main__":
    n.main()
