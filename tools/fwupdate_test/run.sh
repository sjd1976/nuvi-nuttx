#!/bin/bash
# Test common/nuvi_fwupdate.c with both units' settings on a simulated card.
#   run.sh OUTDIR [NUTTX_TREE]
# The per-unit part (image check, sector 0, ops) is cut out of the unit's storage driver.  Compare the transcripts
# in OUTDIR of two versions with diff.
set -e
here=$(cd "$(dirname "$0")" && pwd); out=$1; nx=${2:-$here/../../nuttx}; src=$nx/arch/arm/src; mkdir -p "$out"
unit() {
  local n=$1 file=$2 sym=$3 board=$4 a=$5 b=$6; shift 6
  { echo '#include "card.h"'; echo '#include <arch/board/board.h>'; echo '#include "nuvi_fwupdate.h"'
    echo '#define mutex_t int'; echo 'static int g_lock;'; echo '#define nxmutex_lock(l) ((void)(l), lock_card())'; echo '#define nxmutex_unlock(l) ((void)(l), unlock_card())'
    echo '#define sta206x_wdog_hold hold'; echo "$a"; echo "$b"
    grep -E '^# +define (REGION_FIRST|REGION_END|FWU_TEST_FIRST)' $src/$file
    awk "/^#define FWU_BUF /{p=1} /^\/\* Read the installed region/{p=0} /^#endif \/\* CONFIG_${sym}/{p=0} p" $src/$file
    echo 'void unit_init(void) { nuvi_fwupdate_register(&g_fwu_ops); }'; } > "$out/u$n.c"
  mkdir -p "$out/inc$n/arch/board"; cp $nx/boards/arm/$board/include/board.h "$out/inc$n/arch/board/"
  gcc -O1 -g -Wall -Wno-unused -Wno-int-to-pointer-cast -fsanitize=undefined -fno-sanitize=alignment -I$here -I$here/stub -I$out/inc$n -I$src/common "$@" \
    -o "$out/t$n" $here/test.c "$out/u$n.c" $src/common/nuvi_fwupdate.c
  "$out/t$n" > "$out/t$n.txt" 2>"$out/t$n.err" && echo "nuvi $n: OK ($(wc -l < $out/t$n.txt) lines)" || { echo "nuvi $n: FAILED"; grep -m5 RULE "$out/t$n.txt"; head -5 "$out/t$n.err"; }
}
unit 52 mt3351/mt3351_emmc.c MT3351_FWUPDATE mt3351/nuvi52 '#define emmc_read_block card_read' '#define emmc_write_block card_write' \
  -DUNIT52 -DFIRST=13824u -DEND=118776u -DTEST=96000u -DBASE=0x10032000u -DBUFA=0x11200000 -DBUFL=0x900000 &
unit 1390 sta206x/sta206x_mnand.c STA206X_FWUPDATE sta206x/nuvi1390 '#define mnand_read_blocks(s,b,n) card_read(s,b)' '#define mnand_write_blocks(s,b,n) card_write(s,b)' \
  -DFIRST=0x2600u -DEND=0xa600u -DTEST=0x8600u -DBASE=0x60000u -DBUFA=0x3800000 -DBUFL=0x400000 -DCONFIG_STA206X_WDOG -DCONFIG_RAM_START=0 -DCONFIG_RAM_SIZE=0 &
wait
