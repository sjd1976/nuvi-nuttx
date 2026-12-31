/* nuvi 350: writes the main software (region 0x0e, flash blocks 0x1b..0x68) from RAM.  Runs from our USB monitor; used by
 * tools/nuvi350/install350.py, which prepares the pages.
 *
 * Blocks are only named relative to the region (0..77), so no other block can be erased or written: see row_of().
 * Everything is checked before the first erase.  The first block, which the boot block starts, is erased first and
 * written last: an interrupted install leaves the unit in Garmin's factory loader (then: ramload350.py, and again).
 *
 * Command block at 0x101ff000: magic, mode (MODE_*), number of pages, CRC-32 of the data.
 * Data at 0x10200000: for each page u32 page number in the region, then 2048 data and 64 spare bytes, ascending. */
#include "../monitor/nand_ro.h"

#define FIRST_BLK 0x1bu
#define BLOCKS    78u
#define PPB       64u
#define FULL      2112u
#define REC       (4u + FULL)
#define CMD       ((volatile uint32_t *)0x101ff000u)
#define DATA      ((const uint8_t *)0x10200000u)
#define MAGIC     0x35334e49u
#define MODE_CHECK 1u
#define MODE_WRITE 0x57523045u
#define NONE      0xffffffffu

struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void); uint32_t (*timer)(void); void (*poll)(void); };
static const struct api *A;
static uint8_t buf[FULL] __attribute__((aligned(4)));

static void pr(const char *s) { int n = 0; while (s[n]) n++; A->print(s, n); }
static void hex(uint32_t v) { char b[8]; for (int i = 8; i--; v >>= 4) b[i] = "0123456789abcdef"[v & 15]; A->print(b, 8); }
static uint32_t fail(const char *s, uint32_t v) { pr("FAILED: "); pr(s); pr(" "); hex(v); pr("\n"); return 1; }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static uint32_t crc32(uint32_t c, const uint8_t *p, uint32_t n)
{
  static uint32_t t[256];
  if (!t[1])
    for (uint32_t i = 0; i < 256; i++) { uint32_t x = i; for (int k = 0; k < 8; k++) x = x >> 1 ^ (x & 1 ? 0xedb88320u : 0); t[i] = x; }
  while (n--) c = c >> 8 ^ t[(c ^ *p++) & 255];
  return c;
}

/* page number in the region -> row address in the chip; the only source of addresses for erase and program */
static uint32_t row_of(uint32_t page) { return page < BLOCKS * PPB ? FIRST_BLK * PPB + page : NONE; }

static uint8_t status(void) { NAND_W8(NAND_RO_DIE0 + 2, 0x70); nand_ro_wait(8); return NAND_R8(NAND_RO_DIE0); }
static void row_out(uint32_t row)
{ for (int i = 0; i < 3; i++) NAND_W8(NAND_RO_DIE0 + 4, row >> 8 * i & 255); }

static int erase(uint32_t blk)
{
  uint32_t row = row_of(blk * PPB);
  if (blk >= BLOCKS || row == NONE) return -1;
  NAND_W8(NAND_RO_DIE0 + 2, 0x60); row_out(row); NAND_W8(NAND_RO_DIE0 + 2, 0xd0);
  nand_ro_wait(16);
  if (nand_ro_wait_ready(NAND_RO_DIE0) != 0) return -2;
  return (status() & 0x81) == 0x80 ? 0 : -3;
}

static int program(uint32_t page, const uint8_t *d)
{
  uint32_t row = row_of(page);
  if (row == NONE) return -1;
  NAND_W8(NAND_RO_DIE0 + 2, 0x80); NAND_W8(NAND_RO_DIE0 + 4, 0); NAND_W8(NAND_RO_DIE0 + 4, 0); row_out(row);
  nand_ro_wait(8);
  for (uint32_t i = 0; i < FULL; i++) NAND_W8(NAND_RO_DIE0, d[i]);
  NAND_W8(NAND_RO_DIE0 + 2, 0x10);
  nand_ro_wait(16);
  if (nand_ro_wait_ready(NAND_RO_DIE0) != 0) return -2;
  return (status() & 0x81) == 0x80 ? 0 : -3;
}

/* 0 = the page holds d, or is empty if d is 0 */
static int compare(const struct nand_geom *g, uint32_t page, const uint8_t *d)
{
  uint32_t row = row_of(page);
  if (row == NONE || nand_ro_read_page(g, row, 0, buf, FULL) != 0) return -1;
  for (uint32_t i = 0; i < FULL; i++) if (buf[i] != (d ? d[i] : 0xff)) return 1;
  return 0;
}

static uint32_t verify(const struct nand_geom *g, uint32_t n)
{
  uint32_t k = 0, wrong = 0;
  for (uint32_t p = 0; p < BLOCKS * PPB; p++) {
    const uint8_t *r = DATA + k * REC;
    int used = k < n && rd32(r) == p;
    if (compare(g, p, used ? r + 4 : 0) != 0) wrong++;
    k += used;
    if (p % 16 == 0) A->poll();
  }
  return wrong;
}

/* A factory-bad block has a 0 in the first spare byte of page 0 or 1; pages in use have their page number there.  A page
 * half written or half erased by a power cut still has every 1 bit of its number, so a repair is not refused. */
static int bad_block(const struct nand_geom *g, uint32_t blk)
{
  for (uint32_t p = 0; p < 2; p++) {
    uint32_t row = row_of(blk * PPB + p);
    uint8_t o[3];
    if (row == NONE || nand_ro_read_page(g, row, 0, buf, FULL) != 0) return 1;
    for (int i = 0; i < 3; i++) o[i] = buf[2048 + i];
    for (int i = 0; i < 3; i++) if ((o[i] & (row >> 8 * i & 255)) != (row >> 8 * i & 255)) return 1;
    if (o[0] == 0 && o[1] == 0xff && o[2] == 0xff) return 1;
  }
  return 0;
}

__attribute__((section(".text.first"))) uint32_t install350(const struct api *a)
{
  static const uint8_t id[5] = { 0xec, 0xd3, 0x51, 0x95, 0x58 };
  struct nand_geom g;
  uint32_t mode = CMD[1], n = CMD[2], i, b, last = NONE;
  A = a;
  if (CMD[0] != MAGIC || (mode != MODE_CHECK && mode != MODE_WRITE) || n == 0 || n > BLOCKS * PPB) return fail("command", CMD[0]);
  CMD[0] = 0;                                      /* one command, one run */
  if (crc32(NONE, DATA, n * REC) != ~CMD[3]) return fail("data damaged in RAM", 0);
  for (i = 0; i < n; i++) {
    uint32_t p = rd32(DATA + i * REC);
    if (p >= BLOCKS * PPB || (last != NONE && p <= last) || (i == 0 && p != 0)) return fail("page list", p);
    if (rd32(DATA + i * REC + 4 + 2048) != (row_of(p) | 1u << 24)) return fail("spare bytes of page", p);
    last = p;
  }
  if (nand_ro_init(&g) != 0) return fail("flash chip does not answer", 0);
  for (i = 0; i < 5; i++) if (g.id[i] != id[i]) return fail("other flash chip", rd32(g.id));
  if (g.page_sz != 2048 || g.oob_sz != 64 || g.ppb != PPB || g.row_cyc != 3) return fail("flash geometry", g.page_sz);
  /* Garmin's boot block must be where the layout says, else the block numbers are wrong */
  if (nand_ro_read_page(&g, 4 * PPB, 0, buf, FULL) != 0 || rd32(buf) != 0xea000002u || rd32(buf + 2048) != (4 * PPB | 1u << 24))
    return fail("boot block not found", rd32(buf));
  if (!(status() & 0x80)) return fail("flash is write-protected", status());
  for (b = 0; b < BLOCKS; b++) { if (bad_block(&g, b)) return fail("bad block", FIRST_BLK + b); A->poll(); }
  if (mode == MODE_CHECK) { pr("check OK, pages "); hex(n); pr(" different now "); hex(verify(&g, n)); pr("\n"); return 0; }

  pr("erasing\n");
  for (b = 0; b < BLOCKS; b++) { A->poll(); if (erase(b) != 0) return fail("erase, block", b); }
  pr("writing\n");
  for (b = BLOCKS; b--; )
    for (i = 0; i < n; i++) {
      const uint8_t *r = DATA + i * REC;
      uint32_t p = rd32(r);
      if (p / PPB != b) continue;
      if (program(p, r + 4) != 0) return fail("write, page", p);
      if (compare(&g, p, r + 4) != 0) return fail("read back, page", p);
      if (p % 4 == 0) A->poll();
    }
  pr("reading everything back\n");
  i = verify(&g, n);
  if (i) return fail("pages wrong", i);
  pr("INSTALLED, all pages read back right\n");
  return 0;
}
