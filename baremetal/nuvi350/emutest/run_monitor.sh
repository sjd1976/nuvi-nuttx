#!/bin/sh
# usage: run_monitor.sh [OUTDIR] [200]   (200: the nuvi 200 loader)
# Simulated USB host against ../monitor/ldr.bin (ldr200.bin): enumeration, every command, a program upload + run,
# idle host, second reset, a stuck controller, and an unknown USB setup (must not touch the hardware).
set -e
cd "$(dirname "$0")"; out=${1:-/tmp}
L=ldr$2.bin; make -s -C ../monitor $L
F="-marm -march=armv5te -O1 -ffreestanding -nostdlib -Wall -Wextra ${2:+-DNUVI200}"
arm-none-eabi-gcc $F -Wl,-Ttext=0x400000,--no-warn-rwx-segments udcsim.c -lgcc -o udcsim.elf
arm-none-eabi-gcc -marm -march=armv5te -c testprog.S -o testprog.o && arm-none-eabi-objcopy -O binary testprog.o testprog.bin
fail=0
for k in normal noxcvr; do
  timeout 60 qemu-arm ./udcsim.elf ../monitor/$L testprog.bin "$out/mon_$k.raw" $k > "$out/mon_$k.txt" 2>&1 & eval "p_$k=$!"
done
for k in normal noxcvr; do
  eval "wait \$p_$k" && r=0 || r=$?
  echo "$k: exit $r: $(tr '\n' ' ' < "$out/mon_$k.txt")"; [ $r = 0 ] || fail=1
done
python3 fb2png.py "$out"/mon_normal.raw "$out"/mon_noxcvr.raw
exit $fail
