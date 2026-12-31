/* Runs the real monitor ldr.bin under qemu-arm with a simulated OMAP1 USB device controller and PC.
 * Every peripheral access faults and is decoded here: a wrong width, an access without the right
 * endpoint selected, or a write outside the USB block / OTG_CTRL ends the test with an error.
 * argv: ldr.bin testprog.bin out.raw normal|noxcvr
 *       nuvi 350 start menu, no PC: menu (a touch opens it) | monitor (then touch "USB monitor") | key (button opens it)
 *       | nocard (the countdown ends, there is no card) */
#include <stdint.h>
typedef uint32_t u32; typedef uint16_t u16; typedef uint8_t u8;
static long sc(long n, long a, long b, long c, long d, long e, long f)
{
  register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c, r3 __asm__("r3") = d,
                r4 __asm__("r4") = e, r5 __asm__("r5") = f, r7 __asm__("r7") = n;
  __asm__ volatile ("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
  return r0;
}
static void out(const char *s) { int n = 0; while (s[n]) n++; sc(4, 1, (long)s, n, 0, 0, 0); }
static void outx(const char *s, u32 v) { char b[10]; out(s); for (int i = 0; i < 8; i++) b[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; b[8] = '\n'; b[9] = 0; out(b); }
static const char *g_out;
static u32 g_step;
#ifdef NUVI200
#define FB 0x11f69f80u
#else
#define FB 0x11fb4fc0u
#endif
static void done(int code)
{
  long fd = sc(5, (long)g_out, 01101, 0644, 0, 0, 0);
  sc(4, fd, (long)(FB + 32), 153600, 0, 0, 0);
  sc(248, code, 0, 0, 0, 0, 0); for (;;) ;
}
static int ui;                                  /* start menu test without a PC: 0 = none, else a letter for the mode */
static void bad(const char *why, u32 v) { outx(why, v); outx("  at host step ", g_step); done(1); }
void *memset(void *d, int v, unsigned n) { volatile u8 *p = d; while (n--) *p++ = (u8)v; return d; }
void *memcpy(void *d, const void *s, unsigned n) { volatile u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }

/* ---- controller ---- */
struct ep { u8 b[64]; int n, rd, en, ack, stall; };
static void pc_step(void);
static struct ep e[2][2];                       /* [endpoint][IN] */
static u16 ep_num, syscon1, irq, devstat, rxcfg[16] = {0x3001}, txcfg[16];
static u32 otg_ctrl, t32;
static u32 ms(void) { return t32 / 33; }
static u8 setup[8]; static int setup_rd, stalled, hwcfg, noxcvr, wedged;
static struct ep *sel(void)
{
  if (!(ep_num & 0x20)) bad("endpoint register used without EP_SEL, EP_NUM=", ep_num);
  if ((ep_num & 15) > 1) bad("endpoint not set up ", ep_num);
  return &e[ep_num & 15][(ep_num >> 4) & 1];
}
static u32 udc_rd(u32 o, int w)
{
  struct ep *p;
  if (w != 2 && !(o == 8 && w == 1)) bad("USB read of wrong width at ", o);
  switch (o) {
  case 0x08:
    if (ep_num == 0x40) { if (setup_rd >= 8) bad("SETUP read past 8 bytes ", 0); u32 v = setup[setup_rd] | setup[setup_rd + 1] << 8; setup_rd += 2; if (setup_rd == 8) irq &= (u16)~4; return v; }
    p = sel(); if (ep_num & 0x10) bad("read from an IN FIFO ", ep_num);
    if (p->rd + w > p->n) bad("read past the packet ", (u32)p->rd);
    { u32 v = p->b[p->rd]; if (w == 2) v |= (u32)p->b[p->rd + 1] << 8; p->rd += w; return v; }
  case 0x10: p = sel(); { int left = p->n - p->rd; return (u32)((p->stall << 5) | (p->ack << 3) | (p->en << 2) | (left == 0) << 1 | (left == 64)); }
  case 0x14: p = sel(); return (u32)(p->n - p->rd);
  case 0x18: return syscon1;
  case 0x20: return devstat;
  case 0x24: return wedged ? 0x123 : (t32 >> 5) & 0x7ff;
  case 0x30: if (!ui) pc_step(); return irq;
  case 0x34: return (irq & 0x20 ? 0x100 : 0) | (irq & 0x10 ? 1 : 0);
  }
  if (o >= 0x80 && o < 0xc0) return rxcfg[(o - 0x80) / 4];
  if (o >= 0xc0 && o < 0x100) return txcfg[(o - 0xc0) / 4];
  bad("unexpected USB read at ", o); return 0;
}
static void udc_wr(u32 o, u32 v, int w)
{
  struct ep *p;
  if (w != 2 && !(o == 8 && w == 1)) bad("USB write of wrong width at ", o);
  if (o >= 0x80 && o < 0x100) {
    if (syscon1 & 0x100) bad("endpoint setup changed while locked ", o);
    if (o >= 0xc0) txcfg[(o - 0xc0) / 4] = (u16)v; else rxcfg[(o - 0x80) / 4] = (u16)v;
    return;
  }
  switch (o) {
  case 0x04: { u16 was = ep_num; ep_num = (u16)v;
    if (v == 0x31 && e[1][1].en) bad("EP1 IN selected while it is armed ", v);
    if (v == 0x21 && e[1][0].en) bad("EP1 OUT selected while it is armed ", v);
    if ((was & 0x20) && !(v & 0x20)) { p = &e[was & 15][(was >> 4) & 1]; p->ack = p->stall = 0; } return; }
  case 0x08:
    p = sel(); if (!(ep_num & 0x10)) bad("write to an OUT FIFO ", ep_num);
    if (p->en) bad("FIFO written while it is being sent ", ep_num);
    if (p->n + w > 64) bad("packet over 64 bytes ", ep_num);
    p->b[p->n++] = (u8)v; if (w == 2) p->b[p->n++] = (u8)(v >> 8); return;
  case 0x0c:
    if ((ep_num & 15) > 1) bad("control of an unknown endpoint ", ep_num);
    p = &e[ep_num & 15][(ep_num >> 4) & 1];
    if (v & 3) { p->n = p->rd = p->en = 0; }
    if (v & 4) { if (!(ep_num & 0x10)) { if (p->rd != p->n) bad("OUT FIFO enabled with unread data ", ep_num); p->n = p->rd = 0; } p->en = 1; }
    return;
  case 0x18: syscon1 = (u16)v; return;
  case 0x1c: if (v & 0x20) stalled = 1; if (v & 8) hwcfg = 1; if (v & 4) hwcfg = 0; return;
  case 0x28: case 0x2c: case 0x40: case 0x44: if (v) bad("interrupts or DMA turned on ", o); return;
  case 0x30: irq &= (u16)~(v & ~4u); return;
  }
  bad("unexpected USB write at ", o);
}

/* ---- PC: a list of transfers, one step per read of the interrupt flags or the 32 kHz timer ---- */
#ifdef NUVI200
static u32 copy_len;
#endif
enum { IDLE, RESET, WEDGE, CTRL, OUT, WANT, LOADDATA, STALLS, END };
static u8 prog[8192]; static u32 prog_n, prog_crc;
struct job { int kind; u8 d[24]; int n; };
#define A4(a) (u8)(a), (u8)((a) >> 8), (u8)((a) >> 16), (u8)((a) >> 24)
#define CMD(t, arg, seq, a, l) { t, arg, seq, 0, A4(a), A4(l) }
#ifdef NUVI200
#define M1 '2'
#define M2 '0'
#else
#define M1 '3'
#define M2 '5'
#endif
static struct job jobs[] = {
  {CTRL, {0x80, 6, 0, 1, 0, 0, 64, 0}, 18}, {CTRL, {0x80, 6, 0, 1, 0, 0, 8, 0}, 8},
  {CTRL, {0x80, 6, 0, 2, 0, 0, 9, 0}, 9}, {CTRL, {0x80, 6, 0, 2, 0, 0, 255, 0}, 32},
  {STALLS, {0x80, 6, 0, 6, 0, 0, 10, 0}, 0}, {CTRL, {0, 9, 1, 0, 0, 0, 0, 0}, 0}, {CTRL, {0x80, 8, 0, 0, 0, 0, 1, 0}, 1},
  {OUT, CMD('V', 0, 1, 0, 0), 12}, {WANT, {'v', 0, 1, 0, 'n', 'u', 'v', 'i', M1, M2, '0'}, 11},
  {OUT, CMD('P', 0, 2, 0x10040000u, 0), 12}, {WANT, {'p', 0, 2, 0, A4(0x10040000u), 2, 0, 0, 0xea}, 12},
  {OUT, CMD('P', 0, 3, 0x20000000u, 0), 12}, {WANT, {'p', 1, 3, 0}, 4},
  {OUT, CMD('P', 0, 4, 0xfffb4008u, 0), 12}, {WANT, {'p', 1, 4, 0}, 4},
  {OUT, CMD('W', 0, 5, 0x10200000u, 5), 17}, {WANT, {'w', 0, 5, 0}, 4},
  {OUT, CMD('D', 1, 6, 0x10200000u, 5), 12}, {WANT, {'d', 0, 6, 0, A4(0x10200000u), 'a', 'b', 'c', 'd', 'e'}, 13},
  {OUT, CMD('W', 0, 7, 0x10040000u, 5), 17}, {WANT, {'w', 6, 7, 0}, 4},
  {OUT, CMD('L', 0, 8, 0x11eff000u, 0x2000u), 12}, {WANT, {'l', 6, 8, 0}, 4},
  {OUT, CMD('L', 0, 9, 0x10100000u, 0), 12}, {WANT, {'l', 0, 9, 0}, 4}, {LOADDATA, {0}, 0}, {WANT, {'l', 0x80, 9, 0}, 12},
  {OUT, CMD('C', 0, 10, 0x10100000u, 0), 12}, {WANT, {'c', 0, 10, 0, A4(0x10100000u)}, 12},
  {OUT, CMD('X', 0, 11, 0x10100000u, 0), 12}, {WANT, {'x', 0, 11, 0}, 4}, {WANT, {'o', 0, 0, 0, 'h', 'e', 'l', 'l', 'o', '\n'}, 10},
  {WANT, {'x', 0x80, 11, 0, 0x34, 0x12, 0, 0}, 8}, {WANT, {'h', 0}, 2},
  {IDLE, {0}, 0}, {RESET, {0}, 0}, {CTRL, {0x80, 6, 0, 1, 0, 0, 64, 0}, 18}, {CTRL, {0, 9, 1, 0, 0, 0, 0, 0}, 0},
  {OUT, CMD('V', 0, 12, 0, 0), 12}, {WANT, {'v', 0, 12, 0}, 4}, {WANT, {'h', 0}, 2},
  {WEDGE, {0}, 0}, {RESET, {0}, 0}, {CTRL, {0x80, 6, 0, 1, 0, 0, 64, 0}, 18}, {CTRL, {0, 9, 1, 0, 0, 0, 0, 0}, 0},
  {OUT, CMD('V', 0, 13, 0, 0), 12}, {WANT, {'v', 0, 13, 0}, 4}, {END, {0}, 0},
};
static int cur, phase, got; static u32 off, idle, nstart;
static void put_job32(struct job *j, int at, u32 v) { for (int i = 0; i < 4; i++) j->d[at + i] = (u8)(v >> (8 * i)); }
static void next(void) { cur++; phase = got = 0; idle = 0; }
static void pc_step(void)
{
  struct job *j = &jobs[cur];
  g_step = (u32)cur;
  if (++idle > 400000) bad("the monitor stopped answering, waiting for ", (u32)(j->d[0] << 8 | phase));
  if (nstart < 3) {                              /* attach, bus reset */
    if (!(syscon1 & 1) || !(syscon1 & 0x100) || !(otg_ctrl & 0x40000)) return;
    if (rxcfg[1] != 0xb009 || txcfg[1] != 0xb011 || rxcfg[0] != 0x3001) bad("wrong buffer layout ", rxcfg[1]);
    if (nstart == 0) { devstat = 0x21; irq |= 8; nstart++; }
    else if (!(irq & 8)) { devstat = 0x07; irq |= 8; nstart++; }
    return;
  }
  switch (j->kind) {
  case IDLE: if (idle > 60000) { outx("idle over, IN packet pending ", (u32)e[1][1].en); next(); } return;
  case RESET:
    if (phase == 0) { memset(e, 0, sizeof e); irq = 0; hwcfg = 0; devstat = 0x21; irq |= 8; phase = 1; return; }
    if (phase == 1 && !(irq & 8)) { devstat = 0x07; irq |= 8; phase = 2; return; }
    if (phase == 2 && !(irq & 8)) next();
    return;
  case WEDGE:                                    /* controller dead until the monitor detaches and reattaches */
    if (phase == 0) { wedged = 1; if (!(syscon1 & 1)) phase = 1; return; }
    if (syscon1 != 0x101) return;
    wedged = 0; next(); return;
  case CTRL: case STALLS:
    if (phase == 0) { memcpy(setup, j->d, 8); setup_rd = 0; stalled = 0; irq |= 4; phase = 1; return; }
    if (irq & 7) return;
    if (stalled) { if (j->kind != STALLS) bad("request refused ", (u32)j->d[1]); next(); return; }
    if (phase == 1 && e[0][1].en) {
      struct ep *p = &e[0][1];
      got += p->n;
      int last = p->n < 64 || got >= j->n;
      if (j->kind == STALLS) bad("answered a request it should refuse ", 0);
      if (got == 18 && j->d[3] == 1 && (p->b[8] != 9 || p->b[10] != 4)) bad("wrong device ID ", p->b[10]);
      p->n = p->rd = p->en = 0; p->ack = 1; irq |= 1;
      if (!last) return;
      if (got != j->n) bad("wrong reply length ", (u32)got);
      if (j->d[0] & 0x80) phase = 2; else next();
    } else if (phase == 2 && e[0][0].en) { e[0][0].en = 0; e[0][0].ack = 1; irq |= 2; next(); }
    if (cur == 6 && !hwcfg) bad("controller not told about the configuration ", 0);
    return;
  case OUT: case LOADDATA: {
    struct ep *p = &e[1][0];
    if (!p->en) return;
    const u8 *s = j->d; int n = j->n;
    if (j->kind == LOADDATA) { s = prog + off; n = prog_n - off > 64 ? 64 : (int)(prog_n - off); }
    if (j->d[0] == 'W' && j->kind == OUT) { memcpy(j->d + 12, "abcde", 5); }
    memcpy(p->b, s, (unsigned)n); p->n = n; p->rd = 0; p->en = 0; p->ack = 1;
    irq |= 0x20;
    idle = 0;
    if (j->kind == LOADDATA) { off += (u32)n; if (off < prog_n) return; }
    next(); return; }
  case WANT: {
    struct ep *p = &e[1][1];
    if (!p->en) return;
    int match = p->n >= j->n || (j->d[0] != 'h' && p->n >= 4);
    int hb = p->b[0] == 'h' && j->d[0] != 'h';
    if (!hb) for (int i = 0; i < j->n && match; i++) if (p->b[i] != j->d[i]) match = 0;
    u8 first = p->b[0], st = p->b[1];
    p->n = p->rd = p->en = 0; p->ack = 1; irq |= 0x10;
    if (hb) return;
    if (!match) bad("unexpected reply (type, status) ", (u32)(first << 8 | st));
    next(); return; }
  case END:
#ifdef NUVI200
    { const u32 *c = (const u32 *)0x11e60000, *f = (const u32 *)0x11e80000;
      if (c[0] != 0x4d524157u || c[1] != copy_len) bad("no copy for reboot, length ", c[1]);
      /* the 16 KB before the end marker are the stack, in use while it copies */
      for (u32 i = 0; i < copy_len / 4; i++) if (c[2 + i] != f[i] && (i < copy_len / 4 - 4097 || i == copy_len / 4 - 1)) bad("copy for reboot differs at ", i * 4);
      out("copy for reboot matches the file\n"); }
#endif
    out("simulated PC: all transfers passed\n"); done(0);
  }
}

#ifdef NUVI200      /* read on the unit */
#define T0 0x3106253fu
#define T1 0x120008efu
#else
#define T0 0x051438efu
#define T1 0x0605093fu
#endif
#ifndef NUVI200
/* ---- nuvi 350: the user, and the touch controller on SPI (mode, position and pen line as the driver expects them) ---- */
static u32 spi_tx, spi_n, spi_v, cs_low;
static int pen_at(int *x, int *y)
{
  u32 t = ms();
  if ((ui == 'm' || ui == 'o') && t > 1000 && t < 1200) { *x = 40; *y = 220; return 1; }
  if (ui == 'o' && t > 2000 && t < 2200) { *x = 160; *y = 160; return 1; }
  if (ui == 'm' && t > 2000 && t < 2200) { *x = 240; *y = 90; return 1; }      /* Garmin: not available here */
  return 0;
}
static u32 spi_rd(u32 a)
{
  int x = 0, y = 0;
  switch (a & 0xff) {
  case 0x24: return noxcvr ? 0 : 0x0b;
  case 0x28: return 0x8000;
  case 0x2c: return 0;
  case 0x30: return 3;
  case 0x38:
    if (!cs_low) bad("SPI read without chip select ", a);
    if (!(spi_n & 1)) return 0;                  /* the dummy read before each byte */
    pen_at(&x, &y);
    { int rx = (16406457 - 65536 * y) / 4250, ry = (22051236 - 65536 * x - 34 * rx) / 5611;
      spi_v = (u32)((spi_tx == 0xd1 ? rx : spi_tx == 0x91 ? ry : 0) << 3) & 0xffff; }
    { u32 b = spi_n == 1 ? spi_v >> 8 : spi_v & 0xff; return b; }
  }
  bad("unexpected SPI read at ", a); return 0;
}
static void spi_wr(u32 a, u32 v)
{
  static u32 tx;
  if ((a & 0xff) == 0x34) { tx = v; return; }
  if ((a & 0xff) != 0x2c) bad("unexpected SPI write at ", a);
  if (v & 2) { spi_tx = tx; spi_n = 0; } else spi_n++;
}
#endif
/* ---- trapped peripheral access ---- */
static u32 mmio_rd(u32 a, int w)
{
  if (a == 0xfffbc410u) {
    if (!ui) pc_step(); else if (ms() > (ui == 'n' ? 8000u : 3500u)) { done(0); }
    return t32 += 16;
  }
#ifndef NUVI200
  if (a >= 0xfffb0c00u && a < 0xfffb0d00u && w == 4) return spi_rd(a);
  if (a == 0xfffbe434u && w == 4) return 1u << 14;
  if (a == 0xfffbe430u && w == 4) return cs_low ? 0 : 2;
  if (a == 0xfffbe42cu && w == 4) { int x, y; return (pen_at(&x, &y) ? 0 : 1u << 14) | (ui == 'k' && ms() > 1000 && ms() < 1200 ? 0 : 8); }
#endif
  if (a >= 0xfffb4000u && a < 0xfffb4100u) return udc_rd(a - 0xfffb4000u, w);
  if (a == 0xfffb7810u && w == 2) return 0x80;    /* SD host without a card: command timeout */
  if (a == 0xfffe1080u && w == 4) return 0;
  if (a == 0xfffbe42cu && w == 4) return 8;       /* power button not pressed */
  if (a == 0xfffbb42cu && w == 4) return 1;       /* nuvi 200: power switch */
  switch (a) {
  case 0xfffb0404u: return noxcvr ? 0 : 0x00030000u;
  case 0xfffb0408u: return 0x80000000u;
  case 0xfffb040cu: return otg_ctrl;
  case 0xfffec000u: return 0xf8000081u; case 0xfffec004u: return T0; case 0xfffec008u: return T1;
  case 0xfffee3c8u: return FB & 0xffff; case 0xfffee3cau: return FB >> 16;
  case 0xfffee3ccu: return (FB + 0x2581e) & 0xffff; case 0xfffee3ceu: return (FB + 0x2581e) >> 16;
  }
  bad("unexpected read at ", a); return 0;
}
static void mmio_wr(u32 a, u32 v, int w)
{
#ifndef NUVI200
  if (a >= 0xfffb0c00u && a < 0xfffb0d00u && w == 4 && !noxcvr) { spi_wr(a, v); return; }
  if ((a == 0xfffbe4b0u || a == 0xfffbe4f0u) && w == 4 && v == 2 && !noxcvr) { cs_low = a == 0xfffbe4b0u; return; }
  if (noxcvr && a >= 0xfffb7800u && a < 0xfffb7840u && w == 2) return;      /* SD card: does not need USB */
  if (noxcvr && a == 0xfffe1080u && w == 4 && v == 1u << 23) return;
#endif
  if (noxcvr) bad("wrote hardware although USB setup is unknown ", a);
  if (a >= 0xfffb4000u && a < 0xfffb4100u) { udc_wr(a - 0xfffb4000u, v, w); return; }
  if (a == 0xfffb040cu && w == 4) { if (v != (otg_ctrl | 0x40000)) bad("other OTG bits changed ", v); otg_ctrl = v; return; }
  if (a >= 0xfffb7800u && a < 0xfffb7840u && w == 2) return;
  if (a == 0xfffe1080u && w == 4 && v == 1u << 23) return;
  bad("write outside the USB block at ", a);
}
static u8 altstack[32768] __attribute__((aligned(8)));
static void segv(int sig, u32 *info, u32 *uc)
{
  (void)sig;
  u32 *r = uc + 8, pc = r[15], a = info[3];       /* r0..pc; si_addr */
  if (a < 0xfffb0000u) { outx("memory fault, pc ", pc); bad("  address ", a); }
  u32 i = *(volatile u32 *)pc, rd = (i >> 12) & 15; int w, ld = (i >> 20) & 1;
  if ((i & 0x0c000000) == 0x04000000) w = i & (1u << 22) ? 1 : 4;
  else if ((i & 0x0e0000f0) == 0x000000b0) w = 2;
  else { bad("unknown access instruction ", i); return; }
  if (!(i & (1u << 24)) || (i & (1u << 21))) bad("write-back access not handled ", i);
  if (a & (u32)(w - 1)) bad("unaligned access ", a);
  if (ld) r[rd] = mmio_rd(a, w); else mmio_wr(a, w == 4 ? r[rd] : w == 2 ? (u16)r[rd] : (u8)r[rd], w);
  r[15] = pc + 4;
}
__attribute__((naked)) static void restorer(void) { __asm__("mov r7, #173\n svc 0"); }
static void tmo(int s) { (void)s; if (noxcvr) { out("USB left alone, reason shown on screen\n"); done(0); } bad("timed out, step ", g_step); }
static void map(u32 a, u32 len) { if ((u32)sc(192, (long)a, (long)len, 7, 0x32, -1, 0) != a) sc(248, 90, 0, 0, 0, 0, 0); }
void cmain(u32 *sp)
{
  char **argv = (char **)(sp + 1);
  g_out = argv[3]; noxcvr = argv[4][0] == 'n' && argv[4][2] == 'x';
  ui = argv[4][0] == 'k' ? 'k' : argv[4][0] == 'm' ? (argv[4][1] == 'o' ? 'o' : 'm') : argv[4][0] == 'n' && argv[4][2] == 'c' ? 'n' : 0;
  map(0x10040000, 0x20000); map(0x10100000, 0x200000); map(FB & ~4095u, 0x27000);
  sc(3, sc(5, (long)argv[1], 0, 0, 0, 0, 0), 0x10040000, 0x20000, 0, 0, 0);
#ifdef NUVI200      /* the loader keeps a copy for `reboot`; the file itself goes behind it, to compare */
  map(0x11e60000, 0x40000);
  copy_len = (u32)sc(3, sc(5, (long)argv[1], 0, 0, 0, 0, 0), 0x11e80000, 0x20000, 0, 0, 0);
#endif
  prog_n = (u32)sc(3, sc(5, (long)argv[2], 0, 0, 0, 0, 0), (long)prog, sizeof prog, 0, 0, 0);
  u32 c = ~0u; for (u32 i = 0; i < prog_n; i++) { c ^= prog[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1))); }
  prog_crc = ~c;
  for (struct job *j = jobs; j->kind != END; j++) {
    if (j->kind == OUT && ((j->d[0] == 'L' && j->d[2] == 9) || j->d[0] == 'C')) put_job32(j, 8, prog_n);
    if (j->kind == WANT && j->d[0] == 'l' && j->d[1] == 0x80) { put_job32(j, 4, prog_n); put_job32(j, 8, prog_crc); }
    if (j->kind == WANT && j->d[0] == 'c') put_job32(j, 8, prog_crc);
  }
  long ss[3] = {(long)altstack, 0, sizeof altstack}; sc(186, (long)ss, 0, 0, 0, 0, 0);
  long sa[5] = {(long)segv, 0x0c000004, (long)restorer, 0, 0}; sc(174, 11, (long)sa, 0, 8, 0, 0);
  long al[5] = {(long)tmo, 0x0c000004, (long)restorer, 0, 0}; sc(174, 14, (long)al, 0, 8, 0, 0);
  sc(104, 0, (long)(long[4]){0, 0, noxcvr ? 2 : 20, 0}, 0, 0, 0, 0);
  __asm__ volatile ("mov r12, #2\n bx %0" :: "r"(0x10040000) : "r12");
}
__attribute__((naked, section(".text.start"))) void _start(void) { __asm__("mov r0, sp\n bic sp, sp, #7\n bl cmain"); }
