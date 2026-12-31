#!/usr/bin/env python3
"""Garmin nuvi 350 (HWID 476, software 6.20) factory-loader flasher: region 0x0e only.

  flash_350.py full IMAGE                                          dry run, sends nothing

Dry run only.  The 350's factory loader does not write flash: its erase command takes only region 0x0c, which is RAM at
0x10040000, and answers status 1 to 0x0e without doing anything (tried 2026-12-31).

Same protocol as the 200; the code is in flash_200.py, this file has the 350's limits.  Only `full` is offered: the
200's test modes rely on a table of its own boot block.  Start the command first, then: hold the power button, press
RESET (behind the antenna), let go after about 5 seconds (well before 30).
Region 0x0e = NAND blocks 0x1b..0x68.  Back up first: backup350.py."""
import os
import sys

import flash_200 as f

f.__doc__ = __doc__
f.MODEL, f.HWID, f.VER = "nuvi 350", 476, 620
f.ENTER = "hold the power button, press RESET, let go after about 5 s"
f.MAX_REGION_0E_LEN = 0x9C0 * 4096                  # 78 blocks of 128 KB
f.ALLOWED_REGIONS = {0x0E}
f.FORBIDDEN_REGIONS = {**f.FORBIDDEN_REGIONS, 0x0F: "unknown, not to be touched", 0x18: "Garmin data", 0x48: "Garmin data",
                       0x30: "GARMIN drive", 0x19: "end of the flash"}
f.KNOWN_IMAGES = {"9b07381b9b181ed44fda7686328c1f5e04c51d3e2326174dfcde45f3281e48c5": "nuvi 350 stock System Software (region 0x0e), HWID 476, ver 6.20"}

f.MODES, f.LIVE_ALLOWED, f.CAPTURES = ["full"], False, "nuvi350"

if __name__ == "__main__":
    f.main()
