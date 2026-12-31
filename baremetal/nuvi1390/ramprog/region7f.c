/* Read-only check of the original firmware's resource archive (region 0x7f), which it needs at run time.
 *   tools/nuvimon.py run baremetal/nuvi1390/ramprog/region7f.bin --seconds 60
 * Prints the boot arguments the loader gave the monitor and the CRC-32 of the first 6,781,744 bytes of the
 * region.  Returns 0x7f000000 = matches 6.30, 0x7f000001 = differs, 0x7f000002 = read error.  Never writes. */
#include "ramlib.h"
#include "../../common/dualboot.h"
#include "../monitor/mnand_ro.h"

#define R7F_FIRST 0xd000u
#define R7F_BYTES 6781744u
#define R7F_CRC   0xe3de4ca8u                      /* resources of 6.30 */
#define BUF ((volatile uint32_t *)0x01800000u)
#define STEP 64u

__attribute__((section(".text.entry"))) uint32_t entry(const struct api *a)
{
  uint32_t c = 0xffffffffu, pos = 0;
  A = a;
  if (res_ok()) {
    pr("boot arguments: ");
    kv("r12", RES_REGS[12]); kv("r11", RES_REGS[11]); kv("r10", RES_REGS[10]); kv("r9", RES_REGS[9]);
    kv("lr", RES_REGS[14]); pr("\n");
  }
  if (mnand_init() < 0) { pr("storage: init failed\n"); return 0x7f000002u; }
  while (pos < R7F_BYTES) {
    uint32_t n = R7F_BYTES - pos;
    if (n > STEP * 512) n = STEP * 512;
    if (mnand_read(R7F_FIRST + pos / 512, BUF, (n + 511) / 512) < 0) { kv("read error at byte", pos); pr("\n"); return 0x7f000002u; }
    c = db_crc_words(c, BUF, n / 4);               /* R7F_BYTES is a multiple of 4 */
    pos += n;
    a->poll();
  }
  kv("region 0x7f crc32", ~c); kv("expected", R7F_CRC);
  pr(~c == R7F_CRC ? "\nOK: resource archive intact\n" : "\nDIFFERENT: do not start the original firmware\n");
  return ~c == R7F_CRC ? 0x7f000000u : 0x7f000001u;
}
