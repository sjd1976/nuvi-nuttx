/* Strictly read-only large-page NAND reader for the nuvi 200 (OMAP16xx).
 * Uses ONLY read-only NAND opcodes: 0xff (reset), 0x90 (read ID),
 * 0x70 (status), and 0x00 / 0x30 (large-page read).
 * Contains no erase or program commands. */
#ifndef NUVI_NAND_RO_H
#define NUVI_NAND_RO_H

#include <stdint.h>
#include "../../../nuttx/arch/arm/src/omap16xx/omap16xx_nandecc.h"

#define NAND_RO_DIE0 0x0c000000u

#define NAND_R8(a)    (*(volatile uint8_t *)(uintptr_t)(a))
#define NAND_W8(a, v) (*(volatile uint8_t *)(uintptr_t)(a) = (uint8_t)(v))

struct nand_geom
{
  uint32_t page_sz;
  uint32_t oob_sz;
  uint32_t ppb;
  uint32_t blk_sz;
  uint32_t row_cyc;
  uint32_t large;
  uint8_t id[5];
};

static void nand_ro_wait(int n)
{
  volatile int i;

  for (i = 0; i < n; i++)
    {
    }
}

static int nand_ro_wait_ready(uint32_t base)
{
  int i;

  NAND_W8(base + 2, 0x70);
  nand_ro_wait(8);
  for (i = 0; i < 2000000; i++)
    {
      if (NAND_R8(base) & 0x40)
        {
          return 0;
        }
    }

  return -1;
}

static int nand_ro_reset(uint32_t base)
{
  NAND_W8(base + 2, 0xff);
  nand_ro_wait(16);
  return nand_ro_wait_ready(base);
}

static int nand_ro_read_id(uint32_t base, uint8_t id[5])
{
  int i;

  for (i = 0; i < 5; i++)
    {
      id[i] = 0;
    }

  if (nand_ro_reset(base) != 0)
    {
      return -1;
    }

  NAND_W8(base + 2, 0x90);
  NAND_W8(base + 4, 0x00);
  nand_ro_wait(16);
  for (i = 0; i < 5; i++)
    {
      id[i] = NAND_R8(base);
    }

  return 0;
}

static void nand_ro_decode_geom(const uint8_t id[5], struct nand_geom *g)
{
  uint8_t dev = id[1];
  uint8_t b3 = id[3];

  /* Default: 128 MB+ large-page NAND */
  g->large = 1;
  g->page_sz = 2048;
  g->oob_sz = 64;
  g->blk_sz = 131072;
  g->ppb = 64;
  g->row_cyc = 3;

  switch (dev)
    {
      case 0x33:
      case 0x73:
      case 0x35:
      case 0x75:
        g->large = 0;
        g->page_sz = 512;
        g->oob_sz = 16;
        g->blk_sz = 16384;
        g->ppb = 32;
        g->row_cyc = 2;
        return;

      case 0x36:
      case 0x76:
      case 0x39:
      case 0x79:
      case 0x71:
      case 0x72:
      case 0x74:
      case 0x78:
        g->large = 0;
        g->page_sz = 512;
        g->oob_sz = 16;
        g->blk_sz = 16384;
        g->ppb = 32;
        g->row_cyc = 3;
        return;

      case 0xa1:
      case 0xb1:
      case 0xc1:
      case 0xd1:
      case 0xf1:
        g->row_cyc = 2;
        break;

      default:
        g->row_cyc = 3;
        break;
    }

  if (b3 != 0x00 && b3 != 0xff && b3 != id[1])
    {
      uint32_t ps = 1024u << (b3 & 3);
      uint32_t bs = 65536u << ((b3 >> 4) & 3);
      uint32_t ob = (8u << ((b3 >> 2) & 1)) * (ps / 512u);

      if (ps >= 1024 && ps <= 8192 && bs >= 65536 && bs <= 524288)
        {
          g->page_sz = ps;
          g->blk_sz = bs;
          g->oob_sz = ob;
          g->ppb = bs / ps;
        }
    }
}

static int nand_ro_init(struct nand_geom *g)
{
  if (nand_ro_read_id(NAND_RO_DIE0, g->id) != 0)
    {
      return -1;
    }

  if ((g->id[0] == 0x00 && g->id[1] == 0x00) ||
      (g->id[0] == 0xff && g->id[1] == 0xff))
    {
      return -2;
    }

  nand_ro_decode_geom(g->id, g);
  if (!g->large || g->page_sz == 0 || g->ppb == 0 || g->blk_sz == 0)
    {
      return -3;
    }

  return 0;
}

static int nand_ro_read_page(const struct nand_geom *g, uint32_t row,
                             uint32_t col, uint8_t *buf, uint32_t len)
{
  uint32_t i;

  NAND_W8(NAND_RO_DIE0 + 2, 0x00);
  NAND_W8(NAND_RO_DIE0 + 4, col & 0xff);
  NAND_W8(NAND_RO_DIE0 + 4, (col >> 8) & 0xff);
  NAND_W8(NAND_RO_DIE0 + 4, row & 0xff);
  NAND_W8(NAND_RO_DIE0 + 4, (row >> 8) & 0xff);
  if (g->row_cyc >= 3)
    {
      NAND_W8(NAND_RO_DIE0 + 4, (row >> 16) & 0xff);
    }

  NAND_W8(NAND_RO_DIE0 + 2, 0x30);
  nand_ro_wait(16);
  if (nand_ro_wait_ready(NAND_RO_DIE0) != 0)
    {
      return -1;
    }

  NAND_W8(NAND_RO_DIE0 + 2, 0x00);
  nand_ro_wait(8);
  for (i = 0; i < len; i++)
    {
      buf[i] = NAND_R8(NAND_RO_DIE0);
    }

  return 0;
}

/* Bits corrected since the start; pages with more flipped bits than that. */
static uint32_t nand_ro_fixed, nand_ro_bad;

/* Like nand_ro_read_page(), with error correction for pages that carry it (omap16xx_nandecc.h); others are returned as
 * they are.  A page beyond correction is only counted: the caller checks a CRC over the whole slot, and that decides. */
static int nand_ro_read_ecc(const struct nand_geom *g, uint32_t row,
                            uint32_t col, uint8_t *buf, uint32_t len)
{
  static uint8_t page[NANDECC_PAGE] __attribute__((aligned(4)));
  static uint8_t spare[NANDECC_SPARE];
  int whole = col == 0 && len == NANDECC_PAGE && ((uintptr_t)buf & 3u) == 0;
  uint8_t *p = whole ? buf : page;             /* no copy for whole pages: this RAM is uncached and slow */
  uint32_t fixed, i;

  if (g->page_sz != NANDECC_PAGE || g->oob_sz != NANDECC_SPARE)
    {
      return nand_ro_read_page(g, row, col, buf, len);
    }

  if (nand_ro_read_page(g, row, 0, p, NANDECC_PAGE) != 0)
    {
      return -1;
    }

  for (i = 0; i < NANDECC_SPARE; i++)          /* the chip goes on into the spare bytes */
    {
      spare[i] = NAND_R8(NAND_RO_DIE0);
    }

  if (nandecc_correct(p, spare, &fixed) == NANDECC_BAD)
    {
      nand_ro_bad++;
    }

  nand_ro_fixed += fixed;
  for (i = 0; !whole && i < len; i++)
    {
      buf[i] = page[col + i];
    }

  return 0;
}

/* Read `len` bytes starting at `start_blk * g->blk_sz + byte_off` on die 0.
 * If `progress` is non-NULL, it is called once per 128 KB block boundary. */
static int nand_ro_read(const struct nand_geom *g, uint32_t start_blk,
                        uint32_t byte_off, uint8_t *dst, uint32_t len,
                        void (*progress)(uint32_t done, uint32_t total))
{
  uint32_t done = 0;
  uint32_t cur_blk = start_blk + (byte_off / g->blk_sz);
  uint32_t in_blk = byte_off % g->blk_sz;
  uint32_t last_cb_blk = ~0u;

  if (!g || !g->large || g->page_sz == 0 || g->blk_sz == 0)
    {
      return -1;
    }

  while (done < len)
    {
      uint32_t page = in_blk / g->page_sz;
      uint32_t col = in_blk % g->page_sz;
      uint32_t row = cur_blk * g->ppb + page;
      uint32_t take = g->page_sz - col;

      if (take > len - done)
        {
          take = len - done;
        }

      if (nand_ro_read_ecc(g, row, col, dst + done, take) != 0)
        {
          return -2;
        }

      done += take;
      in_blk += take;
      if (in_blk >= g->blk_sz)
        {
          in_blk -= g->blk_sz;
          cur_blk++;
        }

      if (progress && (cur_blk != last_cb_blk || done == len))
        {
          last_cb_blk = cur_blk;
          progress(done, len);
        }
    }

  return 0;
}

#endif /* NUVI_NAND_RO_H */
