/* /dev/fwupdate on a simulated card (host).  Prints a transcript: results,
 * status lines and a hash of every card access in order, so two versions of
 * the code can be compared with diff.  Also checks rules that must always
 * hold.  Run by run.sh for both units. */
#include "card.h"
#include <arch/board/board.h>
#include <stdlib.h>
#include <sys/mman.h>
#ifndef FWUIOC_LOADRAM
#  define FWUIOC_LOADRAM 0x1043
#endif
#define NSEC (TEST - FIRST + 4096)                /* simulated from FIRST */
static uint8_t (*card)[512];
bool g_fwu_window;
static const struct file_operations *ops;
static uint64_t loghash; static unsigned nr, nw, nops, bad;
static int fail_op = -1, fail_len, fail_kind;    /* 0 error, 1 silent corruption */
static bool locked;
static void lg(uint32_t a, uint32_t b, const void *d)
{
  const uint8_t *p = d; uint64_t h = loghash ^ a ^ ((uint64_t)b << 32);
  for (int i = 0; i < 512; i++) h = (h ^ p[i]) * 0x100000001b3ull;
  loghash = h * 0x100000001b3ull;
}
#define CHECK(c) do { if (!(c)) { bad++; printf("RULE BROKEN: %s (line %d)\n", #c, __LINE__); } } while (0)
static bool faulty(void) { int k = nops++; return fail_op >= 0 && k >= fail_op && k < fail_op + fail_len; }
int card_read(uint32_t s, uint32_t *b)
{
  bool f = faulty(); nr++; CHECK(locked); CHECK(s >= FIRST && s < FIRST + NSEC);
  if (f && fail_kind == 0) { lg(1, s, card[0]); return -EIO; }
  memcpy(b, card[s - FIRST], 512); if (f) b[5] ^= 0x100; lg(2, s, b); return 0;
}
int card_write(uint32_t s, const uint32_t *b)
{
  bool f = faulty(); nw++; CHECK(locked); CHECK(g_fwu_window); CHECK(s >= FIRST && s < END);
  lg(3, s, b); if (f && fail_kind == 0) return -EIO;
  memcpy(card[s - FIRST], b, 512); if (f) card[s - FIRST][77] ^= 4; return 0;
}
int lock_card(void) { CHECK(!locked); locked = true; return 0; }
void unlock_card(void) { CHECK(locked); locked = false; }
void hold(bool on) { loghash = loghash * 31 + on + 1; }
int register_driver(const char *p, const struct file_operations *f, int m, void *v) { ops = f; printf("%s %o\n", p, m); return 0; }
static uint32_t crc(const uint8_t *p, size_t n) { uint32_t c = ~0u; while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1))); } return ~c; }
static void w32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static uint8_t file[600000]; static uint32_t flen;
static void seal(void)
{ struct nvu_header_s *h = (void *)file; h->payload_crc = crc(file + 64, h->payload_size); h->header_crc = crc(file, offsetof(struct nvu_header_s, header_crc)); }
static void mkfile(uint32_t plen, int seed)
{
  struct nvu_header_s *h = (void *)file; uint8_t *p = file + 64;
  memset(file, 0, sizeof(file)); srand(seed);
  for (uint32_t i = 0; i < plen; i++) p[i] = rand();
  memset(p + plen / 2, 0xff, 2048);
#ifdef UNIT52
  w32(p + 4, BASE + plen - 2); w32(p + 8, BASE + 0x40); w32(p + 0x10, plen - 8); w32(p + plen - 8, 0x444e454c); p[0x40] = 0x4d; p[0x41] = 6;
#else
  w32(p, 0xea000002); w32(p + 4, BASE + plen - 2); w32(p + 8, BASE + 0x40); w32(p + 12, BASE + 0x42); p[0x40] = 0xcc; p[0x41] = 3; p[0x42] = 0x76; p[0x43] = 2;
#endif
  p[plen - 2] = 0x5a; p[plen - 1] = 0xa5;
  memcpy(h->magic, NVU_MAGIC, 8); h->header_size = 64; h->hwid = NVU_HWID; h->payload_size = plen;
  snprintf(h->version, 32, "t%d", seed); flen = plen + 64; seal();
}
static void status(const char *what, int r)
{
  char b[256]; struct file f = { 0 }; int n = ops->read(&f, b, 255); b[n > 0 ? n : 0] = 0;
  printf("%s: %d r%u w%u %016llx %s", what, r, nr, nw, (unsigned long long)loghash, b);
}
static void load(void) { struct file f = { 0 }; ops->ioctl(&f, FWUIOC_RESET, 0); for (uint32_t i = 0; i < flen; i += 4096) ops->write(&f, (char *)file + i, flen - i < 4096 ? flen - i : 4096); }
static bool present(uint32_t at)
{ uint32_t n = flen - 64; return memcmp(card[at - FIRST], file + 64, n) == 0; }
static bool bootable(void)
{ return card[0][4] == file[64 + 4] && memcmp(card[0], file + 64, 512) == 0; }
static int run(const char *what, int mode)
{
  struct file f = { 0 }; nr = nw = nops = 0; loghash = 1; load();
  int r = ops->ioctl(&f, FWUIOC_CHECK, 0); if (r == 0) r = ops->ioctl(&f, FWUIOC_INSTALL, mode);
  CHECK(!locked && !g_fwu_window); status(what, r); return r;
}
int main(void)
{
  struct file f = { 0 }; char nm[64];
  card = malloc(NSEC * 512); memset(card, 0xff, NSEC * 512);
  if (mmap((void *)BUFA, BUFL, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != (void *)BUFA) { perror("mmap"); return 2; }
  unit_init();
  CHECK(ops->ioctl(&f, FWUIOC_INSTALL, FWU_REAL) == -EINVAL);          /* nothing checked */
  mkfile(200000, 1); CHECK(run("first", FWU_REAL) == 0); CHECK(present(FIRST));
  CHECK(run("same again", FWU_REAL) == 0); CHECK(nw == 0);
  mkfile(150002, 2); CHECK(run("smaller", FWU_REAL) == 0); CHECK(present(FIRST));
  CHECK(run("test", FWU_TEST) == 0); CHECK(present(TEST)); CHECK(run("test again", FWU_TEST) == 0); CHECK(nw == 0);
  mkfile(160000, 3); { uint8_t s0[512]; memcpy(s0, card[0], 512); CHECK(run("test, area used", FWU_TEST) == -EEXIST); CHECK(nw == 0 && !memcmp(s0, card[0], 512)); }
  CHECK(ops->ioctl(&f, FWUIOC_INSTALL, 7) == -EINVAL);
  /* faults at every 7th access, short and permanent, reported and silent */
  for (fail_kind = 0; fail_kind < 2; fail_kind++)
    for (int len = 1; len <= 1000000; len = len == 1 ? 2 : len == 2 ? 3 : len == 3 ? 6 : len == 6 ? 1000000 : len + 1)
      for (int at = 0; at < 320; at += 7)
        {
          mkfile(30000 + 2 * at, 1000 + at % 5); fail_op = -1; memset(card, 0x11, 200 * 512); fail_op = at; fail_len = len;
          snprintf(nm, sizeof(nm), "fault k%d n%d @%d", fail_kind, len, at); int r = run(nm, FWU_REAL);
          if (r == 0) CHECK(present(FIRST)); 
          if (r == 0 && fail_kind == 0) CHECK(bootable());
        }
  fail_op = -1;
  /* damaged files: never a single card access */
  srand(5);
  for (int i = 0; i < 3000; i++)
    {
      static uint32_t seq; mkfile(1024 + 2 * (seq++ % 700), i); srand(i * 7 + 1); int kind = i % 6; uint32_t *h = (void *)file;
      if (kind == 0) file[rand() % flen] ^= 1 << (rand() % 8);
      else if (kind == 1) flen -= 1 + rand() % 200;
      else if (kind == 2) { int w = 2 + rand() % 3; h[w] = w == 4 ? rand() % 8000 : rand(); seal(); }
      else if (kind == 3) { w32(file + 64 + 4 * (rand() % 5), rand() % 2 ? BASE + rand() % 4000 : (uint32_t)rand() * 2); if (((struct nvu_header_s *)file)->payload_size == flen - 64) seal(); }
      else if (kind == 4) flen = rand() % 80;
      else { flen += 1 + rand() % 30; }
      nr = nw = 0; loghash = 1; load(); int r = ops->ioctl(&f, FWUIOC_CHECK, 0); snprintf(nm, sizeof(nm), "damaged %d", i); status(nm, r);
      CHECK(nr + nw == 0); if (r < 0) CHECK(ops->ioctl(&f, FWUIOC_INSTALL, FWU_REAL) == -EINVAL);
    }
  ops->ioctl(&f, FWUIOC_RESET, 0); { static char z[65536]; int r = 0; uint32_t t = 0; while ((r = ops->write(&f, z, sizeof(z))) > 0) t += r; printf("full after %u: %d\n", t, r); status("full", r); }
  mkfile(5000, 9); memcpy((void *)BUFA, file, flen); status("loadram", ops->ioctl(&f, FWUIOC_LOADRAM, 0)); status("loadram check", ops->ioctl(&f, FWUIOC_CHECK, 0));
  *(uint8_t *)BUFA = 0; status("loadram none", ops->ioctl(&f, FWUIOC_LOADRAM, 0));
  printf("rules broken: %u\n", bad); return bad != 0;
}
