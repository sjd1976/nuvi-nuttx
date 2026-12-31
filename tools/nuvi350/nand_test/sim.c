#include "sim.h"
#include <stdarg.h>
#include <sys/mman.h>
#include <syslog.h>
#include <unistd.h>
struct sim *S;
bool sim_quiet = true;
uint32_t sim_lcd = LCD_OWN;
uint8_t sim_id[5] = 
#ifdef UNIT350
  { 0xec, 0xd3, 0x51, 0x95, 0x58 };
#else
  { 0xad, 0xdc, 0x80, 0x95, 0xad };
#endif
static struct mtd_dev_s *reg_mtd; static const struct file_operations *reg_fwu;
static int locked;
static uint64_t rs = 88172645463325252ull;
uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 16); }
void rnd_seed(uint32_t s) { rs = 88172645463325252ull ^ ((uint64_t)s * 0x9e3779b97f4a7c15ull); for (int i = 0; i < 8; i++) rnd(); }
void rule(const char *what, uint32_t v) { S->broken++; printf("RULE BROKEN: %s (%#x)\n", what, v); fflush(stdout); }

/* ---- the chip ---- */
static enum { NONE, STATUS, ID, DATA } out;
static uint8_t cmd, addr[5], status, pbuf[PG]; static int naddr; static uint32_t idx, rrow, rcol, pcount;
static bool readmode;
static uint32_t row3(const uint8_t *a) { return a[0] | a[1] << 8 | (uint32_t)a[2] << 16; }
static bool powercut(void) { return S->cut && --S->cut == 0; }
static void do_erase(uint32_t row)
{
  uint32_t b = row / 64;
  if (naddr != 3 || row % 64) rule("erase with a bad address", row);
  if (b < SLOTA || b >= SLOTB) { rule("erase outside slot A and /mnt/cfg", b); return; }
  S->nerase++;
  const uint8_t *m = &S->cell[b][0][2048];                          /* the loader's page number may start with a 0 byte */
  if (m[0] == 0 && row3(m) != row) rule("erase of a factory-bad block", b);
  if (powercut())
    {
      int keep = rnd() % 4;            /* some cells are still charged */
      for (int p = 0; p < 64; p++) for (int i = 0; i < PG; i++)
        S->cell[b][p][i] |= keep == 0 ? 0 : keep == 1 ? rnd() : rnd() | rnd() | rnd() | rnd();
      _exit(77);
    }
  if (S->failblk[b] == 1) { status = 0xc1; return; }
  memset(S->cell[b], 0xff, sizeof S->cell[b]); memset(S->progs[b], 0, 64); memset(S->flipped[b], 0, 64);
  status = 0xc0;
}
static void do_prog(void)
{
  uint32_t row = row3(addr + 2), b = row / 64, p = row % 64;
  if (naddr != 5 || addr[0] || addr[1]) rule("program with a bad address", row);
  if (b < SLOTA || b >= SLOTB) { rule("program outside slot A and /mnt/cfg", b); return; }
  if (pcount != 2048 && pcount != PG) rule("program of an odd length", pcount);
  if (S->progs[b][p]++) rule("page programmed twice without erase", row);
  S->nprog++;
  uint8_t *c = S->cell[b][p];
  if (powercut())
    {
      S->progs[b][p] = 0;                  /* may look erased and be used again */
      S->flipped[b][p] = 1;                /* a nearly finished page has used up its one bit per 256 bytes */
      int k = rnd() % 4; uint32_t upto = rnd() % (pcount + 1);
      for (uint32_t i = 0; i < pcount; i++)
        c[i] &= k == 0 ? 0xff : k == 1 ? (i < upto ? pbuf[i] : 0xff) : k == 2 ? pbuf[i] | rnd() : pbuf[i] | (rnd() & rnd() & rnd() & rnd() & rnd());
      _exit(77);
    }
  if (S->failblk[b] == 1) { c[7] &= pbuf[7]; status = 0xc1; return; }
  for (uint32_t i = 0; i < pcount; i++) c[i] &= pbuf[i];
  if (S->failblk[b] == 2) c[S->nprog * 37 % 2048] ^= 1 << (S->nprog % 8);
  status = 0xc0;
}
uint8_t sim_r8(uint32_t a)
{
  if (a != 0x0c000000u) { rule("read of a wrong address", a); return 0; }
  if (out == STATUS) return status;
  if (out == ID) return idx < 5 ? sim_id[idx++] : 0;
  if (out == DATA)
    {
      if (rrow / 64 >= NBLK) { rule("read outside the simulated chip", rrow); return 0; }
      if (rcol >= PG) { rule("read past the page", rrow); return 0; }
      return S->cell[rrow / 64][rrow % 64][rcol++];
    }
  rule("read without a command", cmd); return 0;
}
void sim_w8(uint32_t a, uint8_t v)
{
  if (a == 0x0c000002u)
    switch (v)
      {
        case 0xff: out = NONE; status = 0xc0; cmd = v; readmode = false; break;
        case 0x90: cmd = v; naddr = 0; break;
        case 0x70: out = STATUS; break;
        case 0x00: if (readmode && cmd == 0x30) { out = DATA; readmode = false; } else { cmd = 0; naddr = 0; } break;
        case 0x30:
          if (cmd != 0 || naddr != 5) rule("read start without 5 address bytes", naddr);
          rcol = addr[0] | addr[1] << 8; rrow = row3(addr + 2); cmd = 0x30; readmode = true; status = 0xc0; S->nread++; break;
        case 0x60: cmd = v; naddr = 0; readmode = false; break;
        case 0xd0: if (cmd != 0x60) rule("erase start without its first command", cmd); else do_erase(row3(addr)); cmd = v; break;
        case 0x80: cmd = v; naddr = 0; pcount = 0; readmode = false; memset(pbuf, 0xff, PG); break;
        case 0x10: if (cmd != 0x80) rule("program start without its first command", cmd); else do_prog(); cmd = v; break;
        default: rule("unknown NAND command", v);
      }
  else if (a == 0x0c000004u)
    {
      if (naddr < 5) addr[naddr++] = v; else rule("too many address bytes", cmd);
      if (cmd == 0x90) { out = ID; idx = 0; }
    }
  else if (a == 0x0c000000u)
    { if (cmd != 0x80 || naddr != 5 || pcount >= PG) rule("data written outside a program command", cmd); else pbuf[pcount++] = v; }
  else rule("write to a wrong address", a);
}

/* ---- around the driver ---- */
uint32_t sim_reg(uint32_t a) { if (a != 0xfffec004u) rule("register", a); return 0x31062400u | sim_lcd; }
void sim_lock(int on) { if (locked == on) rule("lock", on); locked = on; }
void syslog(int pri, const char *f, ...)
{
  char b[300]; va_list ap; va_start(ap, f); vsnprintf(b, sizeof b, f, ap); va_end(ap); (void)pri;
  if (strstr(b, "ecc ")) { if (strstr(b, "UNCORR")) S->nuncorr++; else S->ncorr++; }
  if (!sim_quiet) printf("   %s", b);
}
int register_driver(const char *p, const struct file_operations *f, int m, void *v) { (void)p; (void)m; (void)v; reg_fwu = f; return 0; }
int register_mtddriver(const char *p, struct mtd_dev_s *d, int m, void *v) { (void)p; (void)m; (void)v; reg_mtd = d; return 0; }
int omap16xx_nand_initialize_new(void); int omap16xx_nand_initialize_old(void);
static struct drv start(int (*f)(void)) { reg_mtd = NULL; reg_fwu = NULL; locked = 0; struct drv d = { 0 }; d.ret = f(); d.mtd = reg_mtd; d.fwu = reg_fwu; return d; }
struct drv drv_new(void) { return start(omap16xx_nand_initialize_new); }
#ifdef HAVE_OLD
int have_old = 1;
struct drv drv_old(void) { return start(omap16xx_nand_initialize_old); }
#else
int have_old = 0;
struct drv drv_old(void) { return drv_new(); }
int menu_old(uint32_t b, const char *m, uint8_t *o, uint32_t *l) { return menu_new(b, m, o, l); }
#endif
void sim_erase_all(void) { int broken = S->broken; memset(S, 0, sizeof *S); S->broken = broken; memset(S->cell, 0xff, sizeof S->cell); }
void sim_init(void)
{
  S = mmap(NULL, sizeof *S, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  void *p = mmap((void *)0x11c00000, 0x200000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  if (S == MAP_FAILED || p != (void *)0x11c00000) { perror("mmap"); exit(2); }
  sim_erase_all();
}
void loader_write(uint32_t blk, const uint8_t *d, uint32_t len, int junk)
{
  for (uint32_t o = 0; o < len || o % 131072; o += 2048)
    {
      uint32_t row = blk * 64 + o / 2048; uint8_t *c = S->cell[row / 64][row % 64];
      memset(c, 0xff, PG); if (o < len) memcpy(c, d + o, len - o < 2048 ? len - o : 2048);
      c[2048] = row; c[2049] = row >> 8; c[2050] = row >> 16;
      if (junk) for (int i = 3; i < 64; i++) c[2048 + i] = rnd();
      S->progs[row / 64][row % 64] = 1;
    }
}
void flip(uint32_t blk, uint32_t page, uint32_t bit) { S->cell[blk][page][bit / 8] ^= 1 << (bit % 8); }
void sim_save(const char *path)
{ FILE *f = fopen(path, "wb"); if (!f || fwrite(S->cell, sizeof S->cell, 1, f) != 1 || fclose(f)) { perror(path); exit(2); } }
