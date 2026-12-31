/* Prints the 64 spare bytes of flash pages of the main software (region 0x0e) of the nuvi 350.  Read-only: uses only the
 * start menu's read functions (nand_ro.h).   nuvimon.py --device 350 run sparedump.bin --seconds 30 */
#include "../monitor/nand_ro.h"
struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void); };
static const struct api *A;
static void hex(uint32_t v, int n)
{ char b[8]; for (int i = n; i--; v >>= 4) b[i] = "0123456789abcdef"[v & 15]; A->print(b, n); }

__attribute__((section(".text.first"))) uint32_t sparedump(const struct api *a)
{
  static uint8_t d[2112] __attribute__((aligned(4)));
  static const uint8_t blk[] = { 0x1b, 0x1c, 0x3f, 0x68 };
  struct nand_geom g;
  A = a;
  if (nand_ro_init(&g) != 0 || g.page_sz != 2048 || g.oob_sz != 64) { A->print("chip?\n", 6); return 1; }
  for (uint32_t b = 0; b < sizeof blk; b++)
    for (uint32_t p = 0; p < 64; p += b ? 21 : 1) {
      if (nand_ro_read_page(&g, blk[b] * g.ppb + p, 0, d, 2048) != 0) { A->print("read?\n", 6); return 2; }
      for (uint32_t i = 0; i < 64; i++) d[2048 + i] = NAND_R8(NAND_RO_DIE0);
      A->print("S ", 2); hex(blk[b], 2); A->print(" ", 1); hex(p, 2); A->print(" ", 1);
      for (uint32_t i = 0; i < 64; i++) hex(d[2048 + i], 2);
      A->print("\n", 1);
    }
  A->print("done\n", 5);
  return 0;
}
