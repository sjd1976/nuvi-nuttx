/* Strictly read-only NAND probe and dumper for the nuvi 200 (OMAP16xx).
 * Uses ONLY read-only NAND opcodes: 0xff (reset), 0x90 (read ID), 0x70 (status),
 * 0x00 / 0x30 / 0x50 (read page / spare). Never issues erase or program commands.
 *
 * Command struct at 0x101ff000 (optional):
 *   +0x00: magic 0x52454144 ("READ") -> dump mode; anything else -> probe mode
 *   +0x04: start_blk (physical block index on die 0)
 *   +0x08: good_blks (number of blocks to copy to dst)
 *   +0x0c: dst       (RAM address in 0x10200000..0x11e00000)
 *   +0x10: skip_bad  (0 = raw physical blocks, 1 = skip factory-bad blocks)
 */
#include <stdint.h>

#define R8(a)  (*(volatile uint8_t *)(uintptr_t)(a))
#define W8(a, v) (*(volatile uint8_t *)(uintptr_t)(a) = (uint8_t)(v))
#define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define W32(a, v) (*(volatile uint32_t *)(uintptr_t)(a) = (uint32_t)(v))

#define NAND_DIE0 0x0c000000u
#define NAND_DIE1 0x0a000000u

#define CMD_ADDR  0x101ff000u
#define CMD_READ  0x52454144u
#define DST_LO    0x10200000u
#define DST_HI    0x11e00000u

struct api
{
  uint32_t version;
  void (*print)(const char *, int);
  uint32_t (*ticks)(void);
  uint32_t (*timer)(void);
  void (*poll)(void);
};

struct geom
{
  uint32_t page_sz;
  uint32_t oob_sz;
  uint32_t ppb;
  uint32_t blk_sz;
  uint32_t row_cyc;
  uint32_t large;
};

static const char g_hex[] = "0123456789abcdef";

static void puts_api(const struct api *a, const char *s)
{
  int n = 0;

  while (s[n])
    {
      n++;
    }

  a->print(s, n);
}

static void puthex(const struct api *a, uint32_t v, int nibs)
{
  char b[8];
  int i;

  for (i = 0; i < nibs; i++)
    {
      b[i] = g_hex[(v >> ((nibs - 1 - i) * 4)) & 15];
    }

  a->print(b, nibs);
}

static void putkv(const struct api *a, const char *k, uint32_t v)
{
  puts_api(a, k);
  puthex(a, v, 8);
  puts_api(a, "\n");
}

static void putbytes(const struct api *a, const uint8_t *p, int n)
{
  int i;

  for (i = 0; i < n; i++)
    {
      char b[3];

      b[0] = g_hex[p[i] >> 4];
      b[1] = g_hex[p[i] & 15];
      b[2] = ' ';
      a->print(b, 3);
    }
}

static void tiny_wait(int n)
{
  volatile int i;

  for (i = 0; i < n; i++)
    {
    }
}

static int nand_wait_ready(uint32_t base)
{
  int i;

  W8(base + 2, 0x70);
  tiny_wait(8);
  for (i = 0; i < 2000000; i++)
    {
      if (R8(base) & 0x40)
        {
          return 0;
        }
    }

  return -1;
}

static int nand_reset(uint32_t base)
{
  W8(base + 2, 0xff);
  tiny_wait(16);
  return nand_wait_ready(base);
}

static int nand_read_id(uint32_t base, uint8_t id[5])
{
  int i;

  for (i = 0; i < 5; i++)
    {
      id[i] = 0;
    }

  if (nand_reset(base) != 0)
    {
      return -1;
    }

  W8(base + 2, 0x90);
  W8(base + 4, 0x00);
  tiny_wait(16);
  for (i = 0; i < 5; i++)
    {
      id[i] = R8(base);
    }

  return 0;
}

static void decode_geom(const uint8_t id[5], struct geom *g)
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

static int nand_read_bytes(uint32_t base, const struct geom *g,
                           uint32_t row, uint32_t col, uint8_t *buf, uint32_t len)
{
  uint32_t i;

  if (g->large)
    {
      W8(base + 2, 0x00);
      W8(base + 4, col & 0xff);
      W8(base + 4, (col >> 8) & 0xff);
      W8(base + 4, row & 0xff);
      W8(base + 4, (row >> 8) & 0xff);
      if (g->row_cyc >= 3)
        {
          W8(base + 4, (row >> 16) & 0xff);
        }

      W8(base + 2, 0x30);
      tiny_wait(16);
      if (nand_wait_ready(base) != 0)
        {
          return -1;
        }

      W8(base + 2, 0x00);
      tiny_wait(8);
    }
  else
    {
      if (col >= g->page_sz)
        {
          W8(base + 2, 0x50);
          W8(base + 4, (col - g->page_sz) & 0xff);
        }
      else
        {
          W8(base + 2, 0x00);
          W8(base + 4, col & 0xff);
        }

      W8(base + 4, row & 0xff);
      W8(base + 4, (row >> 8) & 0xff);
      if (g->row_cyc >= 3)
        {
          W8(base + 4, (row >> 16) & 0xff);
        }

      tiny_wait(16);
      if (nand_wait_ready(base) != 0)
        {
          return -1;
        }
    }

  for (i = 0; i < len; i++)
    {
      buf[i] = R8(base);
    }

  return 0;
}

static int is_bad_block(uint32_t base, const struct geom *g, uint32_t blk,
                        int *err)
{
  uint8_t b0 = 0xff, b1 = 0xff;
  uint32_t col = g->large ? g->page_sz : (g->page_sz + 5);
  uint32_t row0 = blk * g->ppb;

  if (nand_read_bytes(base, g, row0, col, &b0, 1) != 0 ||
      nand_read_bytes(base, g, row0 + 1, col, &b1, 1) != 0)
    {
      *err = 1;
      return 0;
    }

  return (b0 != 0xff || b1 != 0xff) ? 1 : 0;
}

static uint32_t crc32_update(uint32_t c, const uint8_t *p, uint32_t n)
{
  static const uint32_t t[16] =
  {
    0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
    0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
    0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
    0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
  };
  uint32_t i;

  for (i = 0; i < n; i++)
    {
      c ^= p[i];
      c = (c >> 4) ^ t[c & 15];
      c = (c >> 4) ^ t[c & 15];
    }

  return c;
}

static void show_sample_block(const struct api *a, uint32_t base,
                              const struct geom *g, uint32_t blk)
{
  uint8_t dat[16];
  uint8_t oob[16];
  uint32_t row = blk * g->ppb;
  int r1, r2;

  puts_api(a, "blk ");
  puthex(a, blk, 4);
  r1 = nand_read_bytes(base, g, row, 0, dat, 16);
  r2 = nand_read_bytes(base, g, row, g->page_sz, oob, 16);
  if (r1 != 0 || r2 != 0)
    {
      puts_api(a, " TIMEOUT\n");
      return;
    }

  puts_api(a, " d=");
  putbytes(a, dat, 16);
  puts_api(a, " o=");
  putbytes(a, oob, 16);
  puts_api(a, "\n");
}

static uint32_t run_probe(const struct api *a, uint32_t base,
                          const struct geom *g)
{
  static const uint32_t samples[] =
  {
    0x000, 0x020, 0x060, 0x0a0, 0x0c0, 0x2c0, 0x2e0
  };
  uint32_t bad_total = 0;
  uint32_t errs = 0;
  uint32_t blk;
  uint32_t i;

  for (i = 0; i < sizeof(samples) / sizeof(samples[0]); i++)
    {
      show_sample_block(a, base, g, samples[i]);
    }

  puts_api(a, "scan 0000..09df\n");
  for (blk = 0; blk <= 0x9df; blk++)
    {
      uint8_t hdr[16];
      int err = 0;
      uint32_t w0;

      if ((blk & 31) == 0)
        {
          a->poll();
        }

      if (is_bad_block(base, g, blk, &err))
        {
          bad_total++;
          puts_api(a, "BAD ");
          puthex(a, blk, 4);
          puts_api(a, "\n");
        }

      if (err)
        {
          errs++;
        }

      if (nand_read_bytes(base, g, blk * g->ppb, 0, hdr, 16) == 0)
        {
          w0 = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) |
               ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
          if (w0 == 0xea000002u)
            {
              puts_api(a, "HDR ");
              puthex(a, blk, 4);
              puts_api(a, " ");
              putbytes(a, hdr, 16);
              puts_api(a, "\n");
            }
        }
      else
        {
          errs++;
        }
    }

  putkv(a, "bad_total ", bad_total);
  putkv(a, "read_errs ", errs);
  puts_api(a, "probe done\n");
  return errs ? 1u : 0u;
}

static uint32_t run_dump(const struct api *a, uint32_t base,
                         const struct geom *g)
{
  uint32_t start_blk = R32(CMD_ADDR + 0x04);
  uint32_t good_blks = R32(CMD_ADDR + 0x08);
  uint32_t dst = R32(CMD_ADDR + 0x0c);
  uint32_t skip_bad = R32(CMD_ADDR + 0x10);
  uint32_t max_blks;
  uint32_t written_blks = 0;
  uint32_t scanned = 0;
  uint32_t skipped = 0;
  uint32_t errs = 0;
  uint32_t crc = 0xffffffffu;
  uint32_t blk = start_blk;
  uint8_t *out = (uint8_t *)(uintptr_t)dst;

  W32(CMD_ADDR, 0);

  if (dst < DST_LO || dst >= DST_HI || good_blks == 0)
    {
      puts_api(a, "dump refused: bad args\n");
      return 2u;
    }

  max_blks = (DST_HI - dst) / g->blk_sz;
  if (good_blks > max_blks)
    {
      puts_api(a, "dump refused: too large\n");
      return 2u;
    }

  putkv(a, "dump start ", start_blk);
  putkv(a, "dump count ", good_blks);
  putkv(a, "dump dst   ", dst);
  putkv(a, "dump skip  ", skip_bad);

  while (written_blks < good_blks)
    {
      int err = 0;
      uint32_t p;

      a->poll();
      scanned++;
      if (scanned > good_blks + 256)
        {
          puts_api(a, "dump abort: too many bad blocks\n");
          return 3u;
        }

      if (skip_bad && is_bad_block(base, g, blk, &err))
        {
          skipped++;
          puts_api(a, "skip BAD ");
          puthex(a, blk, 4);
          puts_api(a, "\n");
          blk++;
          continue;
        }

      if (err)
        {
          errs++;
        }

      for (p = 0; p < g->ppb; p++)
        {
          uint8_t *dstp = out + written_blks * g->blk_sz + p * g->page_sz;

          if (nand_read_bytes(base, g, blk * g->ppb + p, 0,
                              dstp, g->page_sz) != 0)
            {
              errs++;
            }

          crc = crc32_update(crc, dstp, g->page_sz);
        }

      written_blks++;
      blk++;
    }

  crc ^= 0xffffffffu;
  putkv(a, "dump bytes   ", written_blks * g->blk_sz);
  putkv(a, "dump scanned ", scanned);
  putkv(a, "dump skipped ", skipped);
  putkv(a, "dump errs    ", errs);
  putkv(a, "dump crc32   ", crc);
  puts_api(a, "dump ok\n");
  return errs ? 4u : 0u;
}

__attribute__((section(".text.first"))) uint32_t nandprobe(const struct api *a)
{
  uint8_t id0[5], id1[5];
  struct geom g;
  int r0, r1;

  puts_api(a, "nandprobe (read-only)\n");
  r0 = nand_read_id(NAND_DIE0, id0);
  puts_api(a, "die0 id: ");
  if (r0 == 0)
    {
      putbytes(a, id0, 5);
      puts_api(a, "\n");
    }
  else
    {
      puts_api(a, "TIMEOUT\n");
    }

  r1 = nand_read_id(NAND_DIE1, id1);
  puts_api(a, "die1 id: ");
  if (r1 == 0)
    {
      putbytes(a, id1, 5);
      puts_api(a, "\n");
    }
  else
    {
      puts_api(a, "TIMEOUT\n");
    }

  if (r0 != 0 || (id0[0] == 0x00 && id0[1] == 0x00) ||
      (id0[0] == 0xff && id0[1] == 0xff))
    {
      puts_api(a, "no valid die0 NAND\n");
      return 1u;
    }

  decode_geom(id0, &g);
  putkv(a, "page_sz ", g.page_sz);
  putkv(a, "oob_sz  ", g.oob_sz);
  putkv(a, "ppb     ", g.ppb);
  putkv(a, "blk_sz  ", g.blk_sz);
  putkv(a, "row_cyc ", g.row_cyc);
  putkv(a, "large   ", g.large);

  if (R32(CMD_ADDR) == CMD_READ)
    {
      return run_dump(a, NAND_DIE0, &g);
    }

  return run_probe(a, NAND_DIE0, &g);
}
