#!/bin/bash
# Test the nuvi 52 charger logic (mt3351_power.c) on the PC with a simulated battery and a noisy ADC.
#   run.sh OUTDIR [NUTTX_TREE]
set -e
here=$(cd "$(dirname "$0")" && pwd); out=$1; nx=${2:-$here/../../nuttx}; f=$nx/arch/arm/src/mt3351/mt3351_power.c; mkdir -p "$out"
awk '/^static int adc_mv\(/{p=1} p; p&&/^}/{exit}' "$f" > "$out/adc.inc"
awk '/^#define CHG_PASS_MS/{p=1} /^#ifdef CONFIG_MT3351_BATGAUGE/&&p{exit} p' "$f" | sed '$!b' > "$out/chg.inc"
# the last #endif closes CONFIG_MT3351_CHARGER, opened before the cut
python3 - "$out/chg.inc" <<'P'
import sys
s=open(sys.argv[1]).read(); i=s.rindex('#endif'); open(sys.argv[1],'w').write(s[:i])
P
gcc -O1 -Wall -Wno-unused -fsanitize=undefined -I"$out" -o "$out/t" "$here/test.c" -lm
"$out/t"
