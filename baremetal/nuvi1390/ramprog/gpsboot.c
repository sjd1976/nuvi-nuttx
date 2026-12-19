/* gpsboot.bin - boot the STA2062's on-chip GPS coprocessor the way the stock software does
 * (see docs/nuvi1390_gps.md).
 * Tested 2026-12-18: A alive 6 ms; B alive 3 ms once GPSCKCR = 0x15 (GPSCLK16SEL) during B. -DGPSCK5 = old way.  RAM-only, undone by a power cycle or by
 * clearing 0x101a2000 bit0 (done at the end).
 *
 * Images A (self-test) and B (OS20 runtime) are Garmin's, extracted locally by tools/extract_blobs.py
 * (sha256 prefixes a515e994 / d9a174f2), never committed.
 *
 *   1. hold: 0x101a2000 &= ~1, 0x101a0004 = 0, IRQ 48 stays disabled (we poll)
 *   2. zero GPS RAM 0x10190000..0x1019ffff, copy image, verify
 *   3. 0x101a0004 = 0, run (0x101a2000 |= 1), poll 0x101a0004 for the alive bit (A: bit0, B: bit1) up to 100 ms
 *   4. image B: keep running 5 s, report 0x101a0004 changes and mailbox 0x1019fc80.. dumps (events without any RPC?)
 *   5. hold the coprocessor again.
 */
#include <stdint.h>

struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void);
             uint32_t (*timer)(void); void (*poll)(void); };
static const struct api *A;
#define R32(a) (*(volatile uint32_t *)(a))
#define HZ 3250000u

extern const uint8_t gpsA[], gpsA_end[], gpsB[], gpsB_end[];
__asm__(".section .rodata\n.balign 4\n"
        ".global gpsA\ngpsA: .incbin \"gpsA.bin\"\n.global gpsA_end\ngpsA_end:\n.balign 4\n"
        ".global gpsB\ngpsB: .incbin \"gpsB.bin\"\n.global gpsB_end\ngpsB_end:\n.balign 4\n.text\n");

#define GRAM   0x10190000u
#define DOOR   0x101a0000u
#define PEND   0x101a0004u
#define MASK   0x101a0008u
#define RUN    0x101a2000u

static int len(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void pr(const char *s) { A->print(s, len(s)); }
static void hx(uint32_t v, int n) { char b[9]; for (int i = 0; i < n; i++) b[i] = "0123456789abcdef"[(v >> (4 * (n - 1 - i))) & 15]; b[n] = 0; pr(b); }

/* MSP1 init + 5 RF front-end register writes (the values the stock software writes every boot) */
static void msp1_rf_init(void)
{
  const uint32_t M = 0x101f1000;
  static const uint8_t rv[][2] = {{0x40,0x03},{0x41,0xc7},{0x42,0x10},{0x52,0x04},{0x60,0x80}};
  R32(M+4) = 0; R32(M+8) = 0; R32(M+0xc) = 0; R32(M+0x10) = 0; R32(M+0x18) = 0;
  R32(M+8) = 0xca00c; R32(M+0xc) = 0xca00c; R32(M+0x10) = 0x7012c; R32(M+0x18) = 0; R32(M+4) = 0x517101;
  for (unsigned i = 0; i < 5; i++) {
    R32(M) = (uint32_t)rv[i][0] << 8 | rv[i][1];
    uint32_t t0 = A->timer(); while (!(R32(M+0x14) & 0x10) && A->timer() - t0 < HZ / 100) ;
    pr(" rf "); hx(rv[i][0], 2); pr("="); hx(rv[i][1], 2); pr(" flr "); hx(R32(M+0x14), 2);
  }
  pr("\n");
}

static int load(const uint8_t *img, const uint8_t *end)
{
  uint32_t n = (uint32_t)(end - img);
  R32(RUN) &= ~1u; R32(PEND) = 0;
  for (uint32_t o = 0; o < 0x10000; o += 4) R32(GRAM + o) = 0;
  for (uint32_t o = 0; o < n; o += 4) {
    uint32_t w = img[o] | img[o + 1] << 8 | (o + 2 < n ? img[o + 2] << 16 : 0) | (o + 3 < n ? (uint32_t)img[o + 3] << 24 : 0);
    R32(GRAM + o) = w;
    if (R32(GRAM + o) != w) { pr("verify fail at "); hx(o, 5); pr("\n"); return -1; }
  }
  pr("loaded "); hx(n, 5); pr(" bytes\n");
  return 0;
}

static uint32_t g_wait = HZ / 10;
static int run_wait(uint32_t bit)
{
  R32(PEND) = 0; R32(RUN) |= 1u;
  uint32_t t0 = A->timer();
  while (A->timer() - t0 < g_wait) {
    uint32_t p = R32(PEND);
    if (p & bit) { pr("alive after "); hx((A->timer() - t0) / 3250, 4); pr(" ms, pend "); hx(p, 8); pr("\n"); R32(PEND) = p & ~bit; return 0; }
    A->poll();
  }
  pr("no alive bit, pend "); hx(R32(PEND), 8); pr("\n");
  return -1;
}

static void dump(uint32_t a, int words)
{
  for (int i = 0; i < words; i++) { if (!(i & 7)) { pr("\n  "); hx(a + 4 * i, 8); pr(":"); } pr(" "); hx(R32(a + 4 * i), 8); }
  pr("\n");
}

__attribute__((section(".text.entry"))) uint32_t entry(const struct api *api)
{
  A = api;
  pr("gpsboot: GPSCKCR "); hx(R32(0x101e0058), 2); pr(" run "); hx(R32(RUN), 8); pr(" pend "); hx(R32(PEND), 8); pr("\n");
  msp1_rf_init();
  /* GPSCKCR = 6, wait for read-back, then = 5 */
  R32(0x101e0058) = 6; { uint32_t t0 = A->timer(); while (R32(0x101e0058) != 6 && A->timer() - t0 < HZ / 100) ; }
  R32(0x101e0058) = 5; { uint32_t t0 = A->timer(); while (R32(0x101e0058) != 5 && A->timer() - t0 < HZ / 100) ; }
  pr("GPSCKCR toggled 6 -> 5, now "); hx(R32(0x101e0058), 2); pr("\n");
  if (load(gpsA, gpsA_end) == 0) run_wait(1u << 0);
  R32(RUN) &= ~1u;
  g_wait = 3 * HZ;
#ifndef GPSCK5
  /* 2026-12-18 live: B passes its DSP-ready wait (0x204c) and raises alive bit1 only with GPSCLK16SEL */
  R32(0x101e0058) = 0x15; pr("GPSCKCR = "); hx(R32(0x101e0058), 2); pr(" (GPSCLK16SEL) for B\n");
#endif
  int okB = load(gpsB, gpsB_end) == 0 && run_wait(1u << 1) == 0;
  {
    /* did it run?  count words that differ from the image / zero fill */
    uint32_t n = (uint32_t)(gpsB_end - gpsB), diff = 0, first = 0, last = 0;
    for (uint32_t o = 0; o < 0x10000; o += 4) {
      uint32_t w = 0;
      if (o < n) w = gpsB[o] | gpsB[o + 1] << 8 | (o + 2 < n ? gpsB[o + 2] << 16 : 0) | (o + 3 < n ? (uint32_t)gpsB[o + 3] << 24 : 0);
      if (R32(GRAM + o) != w) { if (!diff) first = o; last = o; diff++; }
    }
    pr("B: changed words "); hx(diff, 5); pr(" first "); hx(first, 5); pr(" last "); hx(last, 5);
    pr(" pend "); hx(R32(PEND), 8); pr(" door "); hx(R32(DOOR), 8);
    pr(" progress "); hx(R32(GRAM + 0xf2d0), 8); pr(" lr_irq "); hx(R32(GRAM + 0xfc1c), 8); pr("\n");
    if (diff) {
      /* list changed words as ranges: start..end */
      uint32_t rs = 0xffffffff, prev = 0; int nr = 0;
      for (uint32_t o = 0; o <= 0x10000 && nr < 40; o += 4) {
        uint32_t w = 0; int ch = 0;
        if (o < 0x10000) {
          if (o < n) w = gpsB[o] | gpsB[o + 1] << 8 | (o + 2 < n ? gpsB[o + 2] << 16 : 0) | (o + 3 < n ? (uint32_t)gpsB[o + 3] << 24 : 0);
          ch = R32(GRAM + o) != w;
        }
        if (ch && rs == 0xffffffff) rs = o;
        if (!ch && rs != 0xffffffff) { pr(" "); hx(rs, 4); pr("-"); hx(prev, 4); rs = 0xffffffff; nr++; }
        if (ch) prev = o;
      }
      pr("\n");
      pr("0x0000:"); dump(GRAM, 16);
      pr("0xfb80:"); dump(GRAM + 0xfb80, 64);
    }
  }
  if (okB) {
    R32(MASK) = (1u << 14) | (1u << 15);
    uint32_t t0 = A->timer(), last = R32(PEND); int ev = 0;
    while (A->timer() - t0 < 5 * HZ && ev < 8) {
      uint32_t p = R32(PEND);
      if (p != last) {
        pr("["); hx((A->timer() - t0) / 3250, 4); pr("] pend "); hx(p, 8);
        if (p & (1u << 14)) { pr(" event id "); hx(R32(0x1019fc80), 8); dump(0x1019fc80, 16); ev++; }
        else pr("\n");
        last = p;
      }
      A->poll();
    }
    pr("mailbox at end:"); dump(0x1019fc80, 24);
  }
  R32(RUN) &= ~1u; R32(PEND) = 0; R32(MASK) = 0;
#ifndef GPSCK5
  R32(0x101e0058) = 5;
#endif
  pr("gpsboot: coprocessor held again\n");
  return 0;
}
