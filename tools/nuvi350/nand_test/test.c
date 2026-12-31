/* The real NAND driver (new and old), start menu reader (new and old) and littlefs on a simulated chip.  Run by run.sh. */
#include "sim.h"
#include "omap16xx_nandecc.h"
#include "lfs.h"
#include <stddef.h>
#include <arch/board/board.h>
#include <sys/wait.h>
#include <unistd.h>
#define CHECK(c) do { if (!(c)) { S->broken++; printf("FAILED: %s (line %d)\n", #c, __LINE__); fflush(stdout); if (S->broken > 20) exit(1); } } while (0)
static void fill(uint8_t *p, uint32_t n) { while (n--) *p++ = rnd(); }
/* A bit that ECC covers: data, codes (22 of 24 bits each) or marker */
static uint32_t coded_bit(int chunk, bool data_only)
{
  uint32_t r = rnd() % (data_only ? 2048 : 2070);
  return r < 2048 ? chunk * 2048 + r : (2048 + 40 + chunk * 3) * 8 + (r - 2048);
}
static uint32_t crc(const uint8_t *p, uint32_t n)
{
  static uint32_t t[256]; uint32_t c = ~0u;
  if (!t[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t x = i; for (int k = 0; k < 8; k++) x = (x >> 1) ^ (0xedb88320u & (0u - (x & 1))); t[i] = x; }
  while (n--) c = (c >> 8) ^ t[(c ^ *p++) & 255];
  return ~c;
}

/* ---- the code itself: every single flip, every pair in a chunk, marker ---- */
static void t_code(void)
{
  static uint8_t a[PG] __attribute__((aligned(4))), b[PG] __attribute__((aligned(4))); uint32_t fx, n1 = 0, n2 = 0, nm = 0;
  memset(a, 0xff, PG); nandecc_make(a, a + 2048); for (int i = 40; i < 64; i++) CHECK(a[2048 + i] == 0xff);
  for (int round = 0; round < 3; round++)
    {
      fill(a, 2048); if (round == 1) memset(a, 0, 2048); if (round == 2) { memset(a, 0xff, 2048); a[5] = 0; }
      nandecc_make(a, a + 2048); CHECK(a[2048] == 0xff && a[2049] == 0xff && a[2050] == 0xff);
      memcpy(b, a, PG); CHECK(nandecc_correct(b, b + 2048, &fx) == NANDECC_OK && fx == 0 && !memcmp(a, b, PG));
      for (uint32_t bit = 0; bit < PG * 8; bit++)
        {
          b[bit / 8] ^= 1 << (bit % 8); int r = nandecc_correct(b, b + 2048, &fx);
          bool code = bit >= (2048 + 40) * 8 && (bit - (2048 + 40) * 8) % 24 < 22;
          CHECK(r == NANDECC_OK && fx == (bit < 16384 || code) && !memcmp(a, b, 2048)); n1++;
          if (bit >= 16384) b[bit / 8] ^= 1 << (bit % 8);
        }
    }
  fill(a, 2048); nandecc_make(a, a + 2048); memcpy(b, a, PG);
#define BITPOS(i) ((i) < 2048 ? 5 * 2048 + (i) : (2048 + 40 + 15) * 8 + (i) - 2048)
  /* the check is linear: a pair's syndrome does not depend on the data, so one chunk covers all */
  { uint32_t syn[2070], base = nandecc_code(a + 5 * 256);
    for (int i = 0; i < 2070; i++) { memcpy(b, a, PG); uint32_t p = BITPOS(i); b[p / 8] ^= 1 << (p % 8); uint8_t *s = b + 2048 + 55;
      syn[i] = (nandecc_code(b + 5 * 256) ^ ~(s[0] | s[1] << 8 | (uint32_t)s[2] << 16)) & 0x3fffff; }
    (void)base;
    for (int i = 0; i < 2070; i++) for (int j = 0; j < i; j++)
      { uint32_t x = syn[i] ^ syn[j]; n2++; CHECK(x != 0 && (x & (x - 1)) != 0 && ((x & 0x7ff) ^ (x >> 11)) != 0x7ff); } }
  for (int k = 0; k < 200000; k++)
    { int i = rnd() % 2070, j = rnd() % 2070; if (i == j) continue; memcpy(b + 1280, a + 1280, 256); memcpy(b + 2048, a + 2048, 64);
      b[BITPOS(i) / 8] ^= 1 << (BITPOS(i) % 8); b[BITPOS(j) / 8] ^= 1 << (BITPOS(j) % 8); CHECK(nandecc_correct(b, b + 2048, &fx) == NANDECC_BAD); }
  /* marker: up to 4 flips are fine, and data flips are still corrected; 5 or more = treated as no marker */
  for (int k = 0; k < 40000; k++)
    { memcpy(b, a, PG); int n = 1 + rnd() % 8; uint64_t m = 0; while (__builtin_popcountll(m) < n) m |= 1ull << (rnd() % 48);
      for (int i = 0; i < 6; i++) b[2048 + 8 + i] ^= m >> (8 * i);
      uint32_t p = rnd() % 16384; b[p / 8] ^= 1 << (p % 8); int r = nandecc_correct(b, b + 2048, &fx); nm++;
      if (n <= 4) CHECK(r == NANDECC_OK && !memcmp(a, b, 2048)); else CHECK(r == NANDECC_NONE && fx == 0); }
  /* random and loader spare bytes never look like a marker */
  for (int k = 0; k < 300000; k++) { fill(b, 8); fill(b + 2048 + 8, 6); uint32_t d = 0; for (int i = 0; i < 6; i++) d += nandecc_ones(b[2048 + 8 + i] ^ nandecc_mark()[i]); CHECK(d > 4); }
  printf("  %u single flips corrected, %u pairs detected, %u damaged markers\n", n1, n2, nm);
}

/* ---- /dev/mtdcfg ---- */
static void good_layout(void) { static uint8_t m[8192]; memset(m, 0, sizeof m); sim_erase_all(); m[0] = 2; m[3] = 0xea; loader_write(RGN, m, sizeof m, 0); memcpy(m, PRE "GARM", 8); loader_write(SLOTB, m, sizeof m, 1); }
static void t_driver(void)
{
  static uint8_t w[8 * 64][2048], r[2048], r3[3 * 2048];
  good_layout();
  /* start conditions */
  sim_lcd = LCD_OTHER; CHECK(drv_new().ret == -ENODEV && drv_new().mtd == NULL); sim_lcd = LCD_OWN;
  { uint8_t v = sim_id[3]; sim_id[3] = 0x15 + 1; CHECK(drv_new().mtd == NULL); sim_id[3] = v; }
  S->cell[RGN][0][3] = 0; CHECK(drv_new().mtd == NULL && drv_new().fwu == NULL); S->cell[RGN][0][3] = 0xea;
  S->cell[SLOTB][0][0] = 0; CHECK(drv_new().mtd == NULL && drv_new().fwu == NULL); S->cell[SLOTB][0][0] = 'N';
  struct drv d = drv_new(); CHECK(d.ret == 0 && d.mtd && d.fwu); CHECK(S->nprog == 0 && S->nerase == 0);
  /* whole store: write, read, one flip in every coded chunk plus marker */
  CHECK(MTD_ERASE(d.mtd, 0, 8) == 8); fill(w[0], sizeof w);
  memset(w[100], 0xff, 2048); memset(w[101], 0, 2048); memset(w[102], 0xff, 2048); w[102][2047] = 0x7f;
  for (int p = 0; p < 512; p += 8) CHECK(MTD_BWRITE(d.mtd, p, 8, w[p]) == 8);
  for (int p = 0; p < 512; p++) { CHECK(MTD_BREAD(d.mtd, p, 1, r) == 1 && !memcmp(r, w[p], 2048)); CHECK(S->cell[CFG + p / 64][p % 64][2048] == 0xff); }
  CHECK(S->ncorr == 0 && S->nuncorr == 0);
  uint32_t nflip = 0;
  for (int round = 0; round < 20; round++)
    {
      static uint8_t save[8][64][PG]; memcpy(save, S->cell[CFG], sizeof save);
      for (int p = 0; p < 512; p++)
        { if (p == 100) { flip(CFG + 1, 36, rnd() % 16384); nflip++; }
          else { for (int c = 0; c < 8; c++, nflip++) flip(CFG + p / 64, p % 64, coded_bit(c, round & 1)); for (int k = rnd() % 5; k; k--) { flip(CFG + p / 64, p % 64, (2048 + 8) * 8 + rnd() % 48); nflip++; } }
          CHECK(MTD_BREAD(d.mtd, p, 1, r) == 1 && !memcmp(r, w[p], 2048)); }
      memcpy(S->cell[CFG], save, sizeof save);
    }
  CHECK(S->nuncorr == 0 && S->ncorr == 16);                         /* log is limited */
  uint32_t nbad = 0;
  for (int k = 0; k < 20000; k++)
    {
      int p = rnd() % 512, c = rnd() % 8; if (p == 100) continue;
      uint8_t save[PG]; uint8_t *cell = S->cell[CFG + p / 64][p % 64]; memcpy(save, cell, PG);
      uint32_t a = coded_bit(c, false), b = coded_bit(c, false); if (a == b) continue; flip(CFG + p / 64, p % 64, a); flip(CFG + p / 64, p % 64, b);
      if (k % 2) CHECK(MTD_BREAD(d.mtd, p, 1, r) == -EILSEQ);
      else { int f = p > 509 ? 509 : p; memset(r3, 0, sizeof r3); CHECK(MTD_BREAD(d.mtd, f, 3, r3) == -EILSEQ); }
      memcpy(cell, save, PG); nbad++;
    }
  /* a page written without ECC: exactly the raw bytes, with every kind of spare content */
  for (int k = 0; k < 3000; k++)
    {
      uint8_t pg[PG]; fill(pg, 2048); memset(pg + 2048, 0xff, 64);
      if (k % 4 == 1) memset(pg, 0xff, 2000);
      if (k % 4 >= 2) { pg[2048] = k; pg[2049] = 5; pg[2050] = 0; }
      if (k % 4 == 3) fill(pg + 2051, 61);
      if (k % 40 == 2) memset(pg, 0xff, 2047), pg[2047] = 0xfe;      /* loader page with a single 0 bit: not "erased" */
      memcpy(S->cell[CFG + 3][7], pg, PG); CHECK(MTD_BREAD(d.mtd, 3 * 64 + 7, 1, r) == 1 && !memcmp(r, pg, 2048));
    }
  /* erased pages: ff, also with any one flipped bit; two flips are shown as they are */
  for (uint32_t bit = 0; bit < PG * 8; bit++)
    { memset(S->cell[CFG][9], 0xff, PG); flip(CFG, 9, bit); CHECK(MTD_BREAD(d.mtd, 9, 1, r) == 1); for (int i = 0; i < 2048; i++) if (r[i] != 0xff) { CHECK(!"erased page"); break; } }
  memset(S->cell[CFG][9], 0xff, PG); flip(CFG, 9, 100); flip(CFG, 9, 9000); CHECK(MTD_BREAD(d.mtd, 9, 1, r) == 1 && r[12] == 0xef);
  /* refusals and random calls */
  CHECK(MTD_ERASE(d.mtd, 8, 1) == -EACCES); CHECK(MTD_ERASE(d.mtd, -1, 1) == -EACCES); CHECK(MTD_BWRITE(d.mtd, 512, 1, r) == -EACCES); CHECK(MTD_BREAD(d.mtd, 511, 2, r3) == -EACCES);
  { static uint8_t big[70 * 2048]; memset(big, 0x5a, sizeof big);
    for (int k = 0; k < 6000; k++)
      { off_t at = (int32_t)(rnd() % 700) - 40; if (k % 9 == 0) at = (int32_t)rnd(); size_t n = rnd() % 4;
        if (k % 3 == 0) MTD_ERASE(d.mtd, k % 2 ? at : at / 64, n);
        else if (k % 3 == 1) { if (at >= 0 && at < 512) S->progs[CFG + at / 64][at % 64] = 0, MTD_BWRITE(d.mtd, at, 1, big); else CHECK(MTD_BWRITE(d.mtd, at, 1, big) < 0); }
        else MTD_BREAD(d.mtd, at, n, big + 64 * 2048); } }
  /* failures: reported to littlefs as "this block is no good" */
  CHECK(MTD_ERASE(d.mtd, 0, 8) == 8);
  S->failblk[CFG + 2] = 1; CHECK(MTD_BWRITE(d.mtd, 128, 1, w[1]) == -EILSEQ); CHECK(MTD_ERASE(d.mtd, 2, 1) == -EILSEQ);
  S->failblk[CFG + 2] = 2; int caught = 0; for (int p = 1; p < 60; p++) { ssize_t x = MTD_BWRITE(d.mtd, 128 + p, 1, w[p]); CHECK(x == 1 || x == -EILSEQ); caught += x < 0; }
  CHECK(caught > 10); S->failblk[CFG + 2] = 0;                       /* one stuck bit is refused although ECC could fix it */
  { static const uint8_t bad[3] = { 0, 0, 0 }; memcpy(&S->cell[CFG + 4][0][2048], bad, 3); uint32_t e = S->nerase; CHECK(MTD_ERASE(d.mtd, 4, 1) == -EILSEQ && S->nerase == e);
    memset(&S->cell[CFG + 4][0][2048], 0xff, 3); S->cell[CFG + 4][1][2048] = 0; CHECK(MTD_ERASE(d.mtd, 4, 1) == -EILSEQ && S->nerase == e);
    S->cell[CFG + 4][1][2048] = 0xff; loader_write(CFG + 4, w[0], 131072, 1); CHECK(MTD_ERASE(d.mtd, 4, 1) == 1); }  /* page numbers are no mark */
  printf("  %u flips corrected, %u double flips reported, %d of 59 stuck bits caught\n", nflip, nbad, caught);
}

/* ---- slot A and B: every pair of driver and menu ---- */
static uint8_t slot[1966080], got[4 << 20], garm[3500000];
static uint32_t mkslot(uint8_t *s, const char *magic, uint32_t addr, uint32_t comp)
{
  uint32_t h[7] = { 1, 1, addr, comp * 2, 0x12345678, comp, 0 }; fill(s + 64, comp);
  if (comp > 40000) memset(s + 64 + 2048 * 5 - 64, 0xff, 4096);      /* pages of ff are left erased */
  h[6] = crc(s + 64, comp); memset(s, 0, 64); memcpy(s, magic, 8); memcpy(s + 8, h, 28); strcpy((char *)s + 36, "test"); return comp + 64;
}
static int install(struct drv *d, const uint8_t *s, uint32_t len)
{
  struct file f = { 0 }; d->fwu->ioctl(&f, FWU200IOC_RESET, 0);
  for (uint32_t o = 0; o < len; o += 65536) if (d->fwu->write(&f, (char *)s + o, len - o < 65536 ? len - o : 65536) < 0) return -EFBIG;
  int r = d->fwu->ioctl(&f, FWU200IOC_CHECK, 0); return r ? r : d->fwu->ioctl(&f, FWU200IOC_INSTALL, 0);
}
static int same(int (*menu)(uint32_t, const char *, uint8_t *, uint32_t *), uint32_t blk, const char *magic, const uint8_t *s, uint32_t len)
{ uint32_t n = 0; int r = menu(blk, magic, got, &n); return r ? r : n + 64 == len && !memcmp(got, s + 64, n) ? 0 : -99; }
static void t_slots(void)
{
  static uint8_t save[NBLK][64][PG]; static uint8_t slot2[1966080]; uint32_t len, glen = mkslot(garm, PRE "GARM", 0x10040000, 3300000);
  uint32_t nfix = 0, nrej = 0;
  printf("  old versions: %s\n", have_old ? "real ones from git" : "NOT AVAILABLE, new ones used instead");
  /* install350.py writes no blank pages: a last block with only its first page in use must not count as bad */
  { good_layout(); struct drv d = drv_new(); len = mkslot(slot, PRE "NUTX", 0x10100000, 5 * 131072 + 1000); loader_write(SLOTA, slot, len, 0);
    uint32_t lb = SLOTA + (len - 1) / 131072; CHECK((len - 1) % 131072 < 2048); memset(S->cell[lb][1], 0xff, 63 * PG); CHECK(install(&d, slot, len) == 0);
    good_layout(); loader_write(SLOTA, slot, len, 0); memset(S->cell[lb][1], 0xff, 63 * PG); S->cell[lb][0][2048] = 0; CHECK(install(&d, slot, len) != 0); }
  for (int o = 0; o < 6; o++)
    {
      good_layout(); loader_write(SLOTB, garm, glen, o % 3 != 0); len = mkslot(slot, PRE "NUTX", 0x10100000, o ? 300000 + rnd() % 100000 : 1966080 - 64);
      if (o < 2) loader_write(SLOTA, slot, len, o);                   /* first install through the preboot loader */
      else { struct drv d = o & 1 ? drv_old() : drv_new(); CHECK(install(&d, slot, len) == 0); }
      CHECK(same(menu_new, SLOTA, PRE "NUTX", slot, len) == 0); CHECK(same(menu_old, SLOTA, PRE "NUTX", slot, len) == 0);
      CHECK(same(menu_new, SLOTB, PRE "GARM", garm, glen) == 0); if (o < 2) CHECK(same(menu_old, SLOTB, PRE "GARM", garm, glen) == 0);
      bool ecc = o >= 2 && !(o & 1 && have_old);
      memcpy(save, S->cell, sizeof save);
      for (int k = 0; k < 6; k++)
        {
          uint32_t pages = (len + 2047) / 2048;
          if (ecc)
            {
              for (uint32_t p = 0; p < pages; p++) if (S->cell[SLOTA + p / 64][p % 64][2048 + 8] == 'N')
                { for (int c = 0; c < 8; c++, nfix++) flip(SLOTA + p / 64, p % 64, coded_bit(c, false)); flip(SLOTA + p / 64, p % 64, (2048 + 8) * 8 + rnd() % 48); }
              CHECK(same(menu_new, SLOTA, PRE "NUTX", slot, len) == 0); CHECK(!have_old || same(menu_old, SLOTA, PRE "NUTX", slot, len) != 0);
              memcpy(S->cell, save, sizeof save);
            }
          uint32_t p = 1 + rnd() % (pages - 2); if (ecc && S->cell[SLOTA + p / 64][p % 64][2048 + 8] != 'N') continue;
          uint32_t b = coded_bit(3, true), b2; do b2 = coded_bit(3, true); while (b2 == b);
          flip(SLOTA + p / 64, p % 64, b); if (ecc) flip(SLOTA + p / 64, p % 64, b2);
          int r = same(menu_new, SLOTA, PRE "NUTX", slot, len); CHECK(r == -4); nrej++;       /* CRC: never started damaged */
          memcpy(S->cell, save, sizeof save);
        }
    }
  /* power cut during an update: the menu starts the old or the new image, or none */
  uint32_t ok_new = 0, ok_old = 0, none = 0, l1, l2;
  for (int k = 0; k < 80; k++)
    {
      good_layout(); struct drv d = k & 1 ? drv_old() : drv_new(); l1 = mkslot(slot, PRE "NUTX", 0x10100000, 200000); l2 = mkslot(slot2, PRE "NUTX", 0x10100000, 180000 + rnd() % 200000);
      CHECK(install(&d, slot, l1) == 0); uint32_t ops = (l2 + 2047) / 2048 + 2; S->cut = 1 + rnd() % (ops + 4); uint32_t sd = rnd();
      pid_t c = fork(); if (!c) { rnd_seed(sd); d = drv_new(); _exit(install(&d, slot2, l2) == 0 ? 0 : 1); }
      int st; waitpid(c, &st, 0); CHECK(WIFEXITED(st) && (WEXITSTATUS(st) == 77 || WEXITSTATUS(st) == 0)); S->cut = 0;
      int a = same(menu_new, SLOTA, PRE "NUTX", slot, l1), b = same(menu_new, SLOTA, PRE "NUTX", slot2, l2); CHECK(a != -99 || b != -99);
      if (!a) ok_old++; else if (!b) ok_new++; else none++; if (WEXITSTATUS(st) == 0) CHECK(!b);
      d = drv_new(); CHECK(d.fwu != NULL);
      /* a cut can leave the mark byte half erased: then the block is refused, as before */
      int again = install(&d, slot2, l2); CHECK(again == 0 || again == -EIO); if (!again) CHECK(same(menu_new, SLOTA, PRE "NUTX", slot2, l2) == 0 && same(menu_old, SLOTA, PRE "NUTX", slot2, l2) == 0);
    }
  /* refused updates write nothing */
  good_layout(); struct drv d = drv_new(); len = mkslot(slot, PRE "NUTX", 0x10100000, 500000);
  S->cell[SLOTA + 2][0][2048] = 0; CHECK(install(&d, slot, len) == -EIO && !S->nprog && !S->nerase); S->cell[SLOTA + 2][0][2048] = 0xff;
  slot[70000] ^= 1; CHECK(install(&d, slot, len) == -EILSEQ && !S->nprog && !S->nerase); slot[70000] ^= 1;
  S->cell[RGN][0][0] = 0; CHECK(install(&d, slot, len) == -ENODEV && !S->nprog && !S->nerase); S->cell[RGN][0][0] = 2;
  S->failblk[(SLOTA + 1)] = 2; CHECK(install(&d, slot, len) != 0); S->failblk[(SLOTA + 1)] = 0; CHECK(same(menu_new, SLOTA, PRE "NUTX", slot, len) != 0);
  CHECK(install(&d, slot, len) == 0 && same(menu_new, SLOTA, PRE "NUTX", slot, len) == 0);
  printf("  %u flips corrected by the new menu, %u damaged slots refused; 80 power cuts: old image %u, new %u, none %u\n", nfix, nrej, ok_old, ok_new, none);
}

/* ---- littlefs on the driver, through NuttX's own block functions (lfs_vfs.c) ---- */
struct lfs_config *vfs_config(struct mtd_dev_s *mtd);
static lfs_t lfs;
static int do_mount(struct drv d, bool format)
{ struct lfs_config *c = vfs_config(d.mtd); if (format && lfs_format(&lfs, c)) return -1; return lfs_mount(&lfs, c); }
#define NF 5
static uint32_t body(int f, uint32_t v, uint8_t *b)                 /* content of file f in version v */
{ uint32_t n = f == 0 ? 700 : f == 1 ? 40 : f == 2 ? 5000 : f == 3 ? 30000 : 200; uint32_t x = f * 1000003u + v * 7919u + 1; for (uint32_t i = 0; i < n; i++) { x = x * 1664525u + 1013904223u; b[i] = x >> 24; } memcpy(b, &v, 4); return n; }
static int put(int f, uint32_t v)                                  /* as the launcher saves: new file, then rename */
{
  static uint8_t b[30000]; char nm[8] = "/fX", nn[8] = "/nX"; lfs_file_t h; uint32_t n = body(f, v, b); nm[2] = nn[2] = '0' + f; int r;
  if ((r = lfs_file_open(&lfs, &h, nn, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC))) return r;
  lfs_ssize_t w = lfs_file_write(&lfs, &h, b, n); r = lfs_file_close(&lfs, &h); if (w < 0) return w; if (r) return r;
  return lfs_rename(&lfs, nn, nm);
}
static int32_t get(int f)                                          /* version, or an error; -1000 = wrong content */
{
  static uint8_t b[30000], c[30001]; char nm[8] = "/fX"; lfs_file_t h; nm[2] = '0' + f; int r = lfs_file_open(&lfs, &h, nm, LFS_O_RDONLY); if (r) return r;
  lfs_ssize_t n = lfs_file_read(&lfs, &h, c, sizeof c); r = lfs_file_close(&lfs, &h); if (n < 0) return n; if (r) return r;
  uint32_t v; memcpy(&v, c, 4); return body(f, v, b) == (uint32_t)n && !memcmp(b, c, n) ? (int32_t)v : -1000;
}
static uint32_t flip_all(void)
{
  uint32_t n = 0;
  for (int b = CFG; b < SLOTB; b++) for (int p = 0; p < 64; p++) if (S->cell[b][p][2048 + 8] == 'N' && !S->flipped[b][p]) { S->flipped[b][p] = 1; for (int c = 0; c < 8; c++, n++) flip(b, p, coded_bit(c, false)); }
  return n;
}
static uint8_t save[offsetof(struct sim, failblk)];                  /* cells and what goes with them */
static void t_lfs(void)
{
  uint32_t nflip = 0;
  /* flips in every page after every step */
  good_layout(); struct drv d = drv_new(); CHECK(do_mount(d, true) == 0); lfs_unmount(&lfs);
  for (uint32_t v = 1; v <= 60; v++)
    {
      CHECK(do_mount(d, false) == 0); for (int f = 0; f < NF; f++) CHECK(put(f, v) == 0); lfs_unmount(&lfs);
      memcpy(save, S, sizeof save); nflip += flip_all();
      CHECK(do_mount(d, false) == 0); for (int f = 0; f < NF; f++) CHECK(get(f) == (int32_t)v);
      if (v % 2) { for (int f = 0; f < NF; f++) CHECK(put(f, v + 1000) == 0); for (int f = 0; f < NF; f++) CHECK(get(f) == (int32_t)v + 1000); }   /* keeps working on flipped pages */
      lfs_unmount(&lfs); if (v % 2 == 0) memcpy(S, save, sizeof save);
    }
  CHECK(S->nuncorr == 0);
  /* a store written by the old driver: read, then taken over; and back again */
  if (have_old)
    {
      good_layout(); d = drv_old(); CHECK(do_mount(d, true) == 0); for (uint32_t v = 1; v < 9; v++) for (int f = 0; f < NF; f++) CHECK(put(f, v) == 0); lfs_unmount(&lfs);
      for (int k = 0; k < 6; k++)
        { d = k & 1 ? drv_old() : drv_new(); CHECK(do_mount(d, false) == 0); for (int f = 0; f < NF; f++) CHECK(get(f) == (k ? 100 + k - 1 : 8));
          for (int i = 0; i < 15 * NF; i++) CHECK(put(i % NF, 100 + k) == 0);
          lfs_unmount(&lfs); }
      /* control: the same flips on an old store are really harmful */
      d = drv_old(); int hurt = 0; memcpy(save, S, sizeof save);
      for (int k = 0; k < 20; k++) { for (int b = CFG; b < SLOTB; b++) for (int p = 0; p < 64; p++) if (S->progs[b][p]) flip(b, p, rnd() % 16384);
        if (do_mount(d, false)) hurt++; else { for (int f = 0; f < NF; f++) if (get(f) != 105) { hurt++; break; } lfs_unmount(&lfs); } memcpy(S, save, sizeof save); }
      CHECK(hurt == 20); printf("  control, old driver with one flip per page: data lost in %d of 20 runs\n", hurt);
    }
  /* double flip in the newest metadata page: an older state or an error, never wrong content; and in file data: an error */
  int older = 0, err = 0;
  good_layout(); d = drv_new(); CHECK(do_mount(d, true) == 0); for (uint32_t v = 1; v < 5; v++) for (int f = 0; f < NF; f++) CHECK(put(f, v) == 0); lfs_unmount(&lfs); memcpy(save, S, sizeof save);
  for (int b = CFG; b < SLOTB; b++) for (int p = 0; p < 64; p++) if (S->progs[b][p])
    { int c = rnd() % 8; uint32_t x = coded_bit(c, true), y; do y = coded_bit(c, true); while (x == y); flip(b, p, x); flip(b, p, y);
      int m = do_mount(d, false); if (m) { CHECK(m == LFS_ERR_CORRUPT); err++; } else { for (int f = 0; f < NF; f++) { int32_t g = get(f); CHECK(g != -1000); if (g < 0) err++; else if (g != 4) older++; } lfs_unmount(&lfs); }
      memcpy(S, save, sizeof save); }
  /* an erased page with a flipped bit where the next write goes; blocks that go bad: littlefs moves on */
  int moved = 0;
  for (int k = 0; k < 30; k++)
    { good_layout(); d = drv_new(); CHECK(do_mount(d, true) == 0); for (int f = 0; f < NF; f++) CHECK(put(f, 1) == 0);
      if (k < 15) { for (int b = CFG; b < SLOTB; b++) for (int p = 0; p < 64; p++) if (!S->progs[b][p]) flip(b, p, rnd() % 16384); lfs_unmount(&lfs); CHECK(do_mount(d, false) == 0); }
      else { int b = CFG + 2 + rnd() % 6; if (k & 1) S->failblk[b] = 1; else S->cell[b][0][2048] = 0; }
      uint32_t bad = 0; for (uint32_t v = 2; v < 12; v++) for (int f = 0; f < NF; f++) if (put(f, v)) bad++;
      CHECK(bad == 0); for (int f = 0; f < NF; f++) CHECK(get(f) == 11); lfs_unmount(&lfs); moved++; }
  printf("  %u flips under littlefs corrected; double flips: %d older versions, %d errors, never wrong data; %d runs with flipped erased pages or a bad block\n", nflip, older, err, moved);
}

/* ---- power cuts while settings are written; the store is never reformatted ---- */
static void t_power(int seed, int ncut)
{
  uint32_t cuts = 0, writes = 0; int32_t have[NF];
  rnd_seed(1000 + seed); good_layout(); struct drv d = drv_new(); CHECK(do_mount(d, true) == 0); for (int f = 0; f < NF; f++) { CHECK(put(f, 1) == 0); have[f] = 1; } lfs_unmount(&lfs);
  for (int k = 0; k < ncut; k++)
    {
      uint32_t sd = rnd(); S->cut = 1 + rnd() % 60; S->progress = 0;
      pid_t c = fork();
      if (!c)
        { rnd_seed(sd); d = drv_new(); if (do_mount(d, false)) _exit(3);
          for (uint32_t i = 0;; i++) { int f = i % NF; if (put(f, have[f] + 1 + i / NF)) _exit(4); S->progress++; } }
      int st; waitpid(c, &st, 0); CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 77); S->cut = 0; cuts++; writes += S->progress;
      if (rnd() % 4 == 0) flip_all();                                /* and flipped bits on top */
      d = drv_new(); int m = do_mount(d, false); CHECK(m == 0); if (m) break;
      for (int f = 0; f < NF; f++)
        { int32_t g = get(f), done = have[f] + (int32_t)((S->progress + NF - 1 - f) / NF); bool cur = S->progress % NF == (uint32_t)f; if (g != done && !(cur && g == done + 1)) printf("file %d: version %d, expected %d%s, cut %d\n", f, g, done, cur ? " or the next" : "", k); CHECK(g == done || (cur && g == done + 1)); have[f] = g; }
      lfs_unmount(&lfs);
    }
  printf("  %u power cuts, %u settings writes in between, every file old or new\n", cuts, writes);
}

/* mknand OUT SLOTA SLOTB new|old|loader clean|flip */
static uint32_t slurp(const char *p, uint8_t *b, uint32_t cap) { FILE *f = fopen(p, "rb"); if (!f) { perror(p); exit(2); } uint32_t n = fread(b, 1, cap, f); fclose(f); return n; }
static int mknand(char **a)
{
  good_layout(); uint32_t g = slurp(a[2], garm, sizeof garm), n = slurp(a[1], slot, sizeof slot); loader_write(SLOTB, garm, g, 1);
  if (a[3][0] == 'l') loader_write(SLOTA, slot, n, 0); else { struct drv d = a[3][0] == 'o' ? drv_old() : drv_new(); if (install(&d, slot, n)) return 1; }
  if (a[4][0] == 'f') for (int b = SLOTA; b < CFG; b++) for (int p = 0; p < 64; p++) if (S->cell[b][p][2048 + 8] == 'N') for (int c = 0; c < 8; c++) flip(b, p, coded_bit(c, false));
  sim_save(a[0]); return S->broken != 0;
}
int main(int argc, char **argv)
{
  sim_init(); rnd_seed(1); const char *t = argc > 1 ? argv[1] : "";
  if (!strcmp(t, "mknand") && argc == 7) return mknand(argv + 2);
  if (!strcmp(t, "old")) return !have_old;
  if (!strcmp(t, "code")) t_code(); else if (!strcmp(t, "driver")) t_driver(); else if (!strcmp(t, "slots")) t_slots();
  else if (!strcmp(t, "lfs")) t_lfs(); else if (!strcmp(t, "power") && argc > 2) t_power(atoi(argv[2]), argc > 3 ? atoi(argv[3]) : 150); else return 2;
  printf("%s%s: %s\n", t, argc > 2 ? argv[2] : "", S->broken ? "FAILED" : "OK"); return S->broken != 0;
}
