#!/bin/bash
# Test the NAND code of the nuvi 200 and 350 on the PC: the real driver, littlefs and start menu against a simulated chip.
#   run.sh OUTDIR [350]
# Needs gcc; for the last part also arm-none-eabi-gcc, qemu-arm and python3-lz4.  littlefs comes from a configured NuttX tree
# (make once); without it those parts are skipped.  Touches no device.
set -e
here=$(cd "$(dirname "$0")" && pwd); root=$here/../../..; nx=$root/nuttx; mon=$root/baremetal/nuvi350/monitor
[ $# = 1 ] || [ "$2" = 350 ] || { sed -n 2,6p "$0"; exit 2; }
unit=${2:-200}; U=; [ $unit = 200 ] || U="-DUNIT350 -DCONFIG_ARCH_BOARD_NUVI350"; [ $unit = 350 ] || U=-DCONFIG_ARCH_BOARD_NUVI200
mkdir -p "$1"; out=$(cd "$1" && pwd); chip=$nx/arch/arm/src/omap16xx
# Last versions without ECC, by the names of the development and of the published repo
pick() { for c in $2; do git -C "$1" cat-file -e "$c^{commit}" 2>/dev/null && { echo $c; return; }; done; echo none; }
OLD_NUTTX=$(pick $nx "752c75ef74 5491ab792f") OLD_MAIN=$(pick $root "2a19718 2e312d2")
skipped=0; skip() { echo "SKIPPED: $*"; skipped=1; }

# The code under test is used as it is, except for the two functions / macros that touch the bus.
driver() { # FILE NAME
  sed -e 's/return \*(volatile uint8_t \*)(uintptr_t)addr;/return sim_r8(addr);/' -e 's/\*(volatile uint8_t \*)(uintptr_t)addr = v;/sim_w8(addr, v);/' \
      -e '1i uint8_t sim_r8(unsigned a); void sim_w8(unsigned a, unsigned char v);' -e '1i #include <stdint.h>' -e "s/omap16xx_nand_initialize/&_$2/" \
      -e 's/4000000; i++/4; i++/' "$1" | sed '1{h;d};2{G}' > "$out/drv_$2.c"
  [ "$(grep -c 'sim_[rw]8(addr' "$out/drv_$2.c")" = 2 ] && ! grep -q 'volatile uint8_t' "$out/drv_$2.c" || { echo "cannot patch $1"; exit 1; }
}
menu() { # FILE NAME
  mkdir -p "$out/menu_$2"
  sed -e 's/^#define NAND_R8(a) .*/uint8_t sim_r8(uint32_t a); void sim_w8(uint32_t a, uint8_t v);\n#define NAND_R8(a) sim_r8(a)/' -e 's/^#define NAND_W8(a, v) .*/#define NAND_W8(a, v) sim_w8(a, v)/' \
      -e 's|"../../../nuttx/arch/arm/src/omap16xx/|"|' "$1" > "$out/menu_$2/nand_ro_sim.h"
  ! grep -q 'volatile uint8_t' "$out/menu_$2/nand_ro_sim.h" || { echo "cannot patch $1"; exit 1; }
}
grep -E '^#define OMAP_(FWU_BUF|FWU_BUFSIZE|LCD_TIMING0) ' $chip/chip.h > "$out/chip_part.h"
mkdir -p "$out/arch/board"; { echo '#include <nuttx/fs/ioctl.h>'; grep FWU200IOC $nx/boards/arm/omap16xx/nuvi$unit/include/board.h; echo 'int omap16xx_nand_initialize_new(void); int omap16xx_nand_initialize_old(void);'; } > "$out/arch/board/board.h"
driver $chip/omap16xx_nand.c new; menu $mon/nand_ro.h new
src="$here/test.c $here/lfs_glue.c $out/drv_new.c"; def=
if [ $unit = 350 ]; then :
elif git -C $nx show $OLD_NUTTX:arch/arm/src/omap16xx/omap16xx_nand.c > "$out/old_nand.c" 2>/dev/null &&
   git -C $root show $OLD_MAIN:baremetal/nuvi350/monitor/nand_ro.h > "$out/old_nand_ro.h" 2>/dev/null; then
  driver "$out/old_nand.c" old; menu "$out/old_nand_ro.h" old; def=-DHAVE_OLD; src="$src $out/drv_old.c"
else skip "old driver and old menu (not in this git history)"; fi
lfs=$nx/fs/littlefs/littlefs
[ -f $lfs/lfs.c ] || { echo "no $lfs: configure and build nuvi200:home once"; exit 1; }
awk '/^static int littlefs_(read|write|erase|sync)_block/{p=1} p; /^}/{p=0}' $nx/fs/littlefs/lfs_vfs.c > "$out/lfs_vfs_part.c"
F="$U -O2 -g -Wall -Wextra -Wno-unused-function -Wno-sign-compare -Wno-int-to-pointer-cast -fsanitize=undefined -fno-sanitize-recover=undefined -I$out -I$here/stub -I$here -I$chip -I$lfs"
oldo=; [ -z "$def" ] || oldo=$out/menu_old.o
L="-DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR"
gcc $F $L -DMENU=menu_new -I"$out/menu_new" -c $here/menu.c -o "$out/menu_new.o"
gcc $U -O2 -fPIC -I$out -I$here/stub -I$chip -I"$out/menu_new" -DMENU=menu_new -c $here/menu.c -o "$out/menu_new.pic.o"
[ -z "$def" ] || gcc $F $L -DMENU=menu_old -I"$out/menu_old" -c $here/menu.c -o "$out/menu_old.o"
gcc $U -O2 -w $def -I$out -I$here/stub -I$here -c $here/sim.c -o "$out/sim.o"
for f in lfs lfs_util; do gcc $U -O2 -w $L -I$out -I$here/stub -I$lfs -c $lfs/$f.c -o "$out/$f.o"; done
gcc $F $L $def -o "$out/test" $src "$out/menu_new.o" $oldo "$out/sim.o" "$out/lfs.o" "$out/lfs_util.o"

backup() {
  mkdir -p $out/backup
  sed -e 's/^#define R8(a) .*/#define R8(a) p_r8(a)/' -e 's/^#define W8(a, v) .*/#define W8(a, v) p_w8(a, v)/' $root/baremetal/nuvi350/ramprog/nandprobe.c > $out/nandprobe_sim.c
  ! grep -q 'volatile uint8_t' $out/nandprobe_sim.c || { echo "cannot patch nandprobe.c"; return 1; }
  gcc $U -O2 -shared -fPIC -I$out -I$here/stub -I$here -o $out/backup/probe.so $here/probe_sim.c $here/sim.c "$out/menu_new.pic.o"
  python3 $here/test_backup.py $out/backup/probe.so $out/backup
}
emu() {
  local B=$out/emu; mkdir -p $B
  make -s -C $mon dual$unit.bin > $B/make.txt; cp $mon/dual$unit.bin $B/menu_new.bin
  arm-none-eabi-gcc $U -marm -march=armv5te -O1 -ffreestanding -nostdlib -Wall -Wextra -Wl,-Ttext=0x400000,--no-warn-rwx-segments $here/menuemu.c -lgcc -o $B/emu.elf
  python3 $here/mkslots.py $B/a.slot $B/b.slot $unit
  local w="new loader" m="new"
  if [ -n "$def" ]; then
    w="new old loader"; m="new old"; rm -rf $B/src; mkdir $B/src; git -C $root archive $OLD_MAIN baremetal | tar x -C $B/src
    make -s -C $B/src/baremetal/nuvi350/monitor dual200.bin >> $B/make.txt; cp $B/src/baremetal/nuvi350/monitor/dual200.bin $B/menu_old.bin
  fi
  local bad=0 r want
  one() { r=0; timeout 60 qemu-arm $B/emu.elf $B/menu_$1.bin $B/nand.img $3 > $B/log.txt 2>&1 || r=$?; echo "  $1 menu, slot A by $2, $3: $(tail -1 $B/log.txt)"; [ $r = $4 ] || { echo "  FAILED: exit $r, expected $4"; bad=1; }; }
  for x in $w; do "$out/test" mknand $B/nand.img $B/a.slot $B/b.slot $x clean; for y in $m; do one $y $x nuttx 42; done; one new $x garmin 43; done
  "$out/test" mknand $B/nand.img $B/a.slot $B/b.slot new flip; one new "new, bits flipped" nuttx 42; [ -z "$def" ] || one old "new, bits flipped" nuttx 3
  [ $bad = 0 ] && echo "emu: OK" || { echo "emu: FAILED"; return 1; }
}
part() { if [ $1 = emu ] || [ $1 = backup ]; then $1; else "$out/test" "$@"; fi > "$out/part_$1$2.txt" 2>&1; }
fail=0; parts=("code" "driver" "slots" "lfs" "power 1" "power 2")
if python3 -c 'import lz4.block' 2>/dev/null; then [ $unit = 350 ] || parts+=("backup"); else skip "backup200.py (python3-lz4 missing)"; fi
if command -v qemu-arm arm-none-eabi-gcc > /dev/null && python3 -c 'import lz4.block' 2>/dev/null; then parts+=("emu"); else skip "the complete menu in qemu-arm"; fi
jobs=${JOBS:-2}; declare -A pid
for p in "${parts[@]}"; do while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.1; done; part $p & pid[$p]=$!; done
for p in "${parts[@]}"; do wait ${pid[$p]} || fail=1; cat "$out/part_${p/ /}.txt"; done
[ $skipped = 0 ] || echo "note: some parts were skipped, see above"
[ $fail = 0 ] && echo "nand_test: all OK" || { echo "nand_test: FAILED"; exit 1; }
