/* Counts the pages with error correction bytes in the NuttX blocks 0x18..0x2e of the nuvi 200.  Read-only: uses only
 * the start menu's read functions (nand_ro.h); prints counts, never content.
 *   nuvimon.py --device 350 run eccscan.bin --seconds 60 */
#include "../monitor/nand_ro.h"
struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void); };
static const struct api *A;
static void pr(const char *s) { int n = 0; while (s[n]) n++; A->print(s, n); }
static void num(const char *k, uint32_t v)
{ char b[8]; int i = 8; do b[--i] = (char)('0' + v % 10); while ((v /= 10) && i); pr(k); A->print(b + i, 8 - i); }

__attribute__((section(".text.first"))) uint32_t eccscan(const struct api *a)
{
  static uint8_t d[NANDECC_PAGE] __attribute__((aligned(4))), s[NANDECC_SPARE];
  struct nand_geom g;
  uint32_t bad = 0;
  A = a;
  if (nand_ro_init(&g) != 0 || g.page_sz != NANDECC_PAGE || g.oob_sz != NANDECC_SPARE) { pr("flash chip not as expected\n"); return 1; }
  for (uint32_t b = 0x18; b <= 0x2e; b++) {
    uint32_t n[5], fixed = 0, f;     /* none, erased+flip, ok, bad, blank */
    for (volatile uint32_t *q = n; q < n + 5; q++) *q = 0;
    for (uint32_t p = 0; p < g.ppb; p++) {
      int blank = 1;
      if (nand_ro_read_page(&g, b * g.ppb + p, 0, d, sizeof d) != 0) { pr("read error\n"); return 2; }
      for (uint32_t i = 0; i < sizeof s; i++) s[i] = NAND_R8(NAND_RO_DIE0);
      int r = nandecc_correct(d, s, &f);
      fixed += f;
      for (uint32_t i = 0; i < sizeof d && blank; i++) blank = d[i] == 0xff;
      n[r == NANDECC_NONE && blank ? 4 : r]++;
    }
    bad += n[NANDECC_BAD];
    num("block ", b); num("  with codes ", n[2]); num("  without ", n[0]); num("  empty ", n[4] + n[1]);
    num("  corrected bits ", fixed); num("  uncorrectable ", n[3]); pr("\n");
  }
  pr("eccscan done\n");
  return bad;
}
