#!/bin/bash
# Test /dev/power of the nuvi 350 and 200 on the PC: the real driver files against simulated pins and clock.
#   run.sh OUTDIR          Needs gcc.  Touches no device.
set -e
[ $# = 1 ] || { sed -n 2,3p "$0"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd); chip=$here/../../../nuttx/arch/arm/src/omap16xx
mkdir -p "$1"; out=$(cd "$1" && pwd); inc=$out/inc; mkdir -p $inc/nuttx/fs
for h in arch clock irq kthread signal config fs/fs; do echo '#include "sim.h"' > $inc/nuttx/$h.h; done
echo '#include "sim.h"' > $inc/arm_internal.h
{ echo '#include "sim.h"'; grep -E '^#define OMAP_(GPIO_|LASTTICK|TIMER1_|TIMER_HZ)' $chip/chip.h; } > $inc/chip.h
fail=0
for unit in 200 350; do
  # the copies are in OUTDIR, so that "chip.h" is the reduced one
  cp $chip/omap16xx_power.c $chip/omap16xx_power$unit.c $chip/omap16xx_power.h $out/
  gcc -DUNIT=$unit -DCONFIG_ARCH_BOARD_NUVI$unit -g -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-int-to-pointer-cast \
      -Wno-format-truncation -fsanitize=undefined,address -fno-sanitize-recover=undefined -I$out -I$inc -I$here \
      -o $out/t$unit $here/test.c $out/omap16xx_power.c $out/omap16xx_power$unit.c
  $out/t$unit || fail=1
done
[ $fail = 0 ] && echo "power_test: all OK" || { echo "power_test: FAILED"; exit 1; }
