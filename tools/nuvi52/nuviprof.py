#!/usr/bin/env python3
"""Resolve the last 'prof' report in a NuttX console log to function names.
   nuviprof.py LOG [ELF]   (ELF default: nuttx/nuttx of this checkout)"""
import os
import re, subprocess, sys
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
log = sys.argv[1]
elf = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, 'nuttx', 'nuttx')
lines = open(log, errors='replace').read().splitlines()
start = max(i for i, l in enumerate(lines) if l.startswith('PROF ') and 'samples' in l)
rep = [l for l in lines[start:] if l.startswith('PROF')]
pcs = [(m.group(1), int(m.group(2))) for l in rep for m in [re.match(r'PROF pc ([0-9a-f]+) (\d+)', l)] if m]
names = subprocess.run(['arm-none-eabi-addr2line', '-f', '-s', '-e', elf] + ['0x' + p for p, _ in pcs],
                       capture_output=True, text=True).stdout.split('\n')
for l in rep:
    if not l.startswith('PROF pc'):
        print(l)
total = sum(n for _, n in pcs) or 1
for k, (pc, n) in enumerate(pcs):
    print('%6d  %08s  %-36s %s' % (n, pc, names[2 * k], names[2 * k + 1] if 2 * k + 1 < len(names) else ''))
