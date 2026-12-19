/* Shared bring-up for 1390 bare-metal images (from M1/M1c, live-proven 2026-12-17):
 * text console on the loader's framebuffer, CP15 helpers, exception screen with probe
 * recovery, MMU-off (identity map checked), vectors at 0, 3.25 MHz timer.
 * Include from exactly one .c file per image; link with ../m1/start.S. */
#ifndef NUVI1390_CONSOLE_H
#define NUVI1390_CONSOLE_H
#include <stdint.h>
#include "font.h"

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define W 480
#define H 272
#define COLS (W / FONT16_W)
#define ROWS (H / FONT16_H)
#define TIMER_CNT 0x101e3044u
#define TIMER_HZ  3250000u     /* confirmed by stopwatch (30 s -> 30) */

#define C_BG     0x0008
#define C_TEXT   0xffff
#define C_HEAD   0xffe0
#define C_OK     0x07e0
#define C_BAD    0xf800
#define C_DIM    0x8410

extern const uint32_t vec_start[], vec_end[];
uint32_t probe_read(uint32_t addr);
void probe_write(uint32_t addr, uint32_t val);

volatile uint32_t g_probe = 0, g_fault = 0;
static volatile uint16_t *g_fb = (volatile uint16_t *)0;
static unsigned g_row = 0, g_col = 0;
static uint16_t g_fg = C_TEXT, g_bg = C_BG;
static unsigned g_rowmin = 0;      /* rows above this are protected (snapshot screen) */

/* ---------- console (as M1) ---------- */
static uint16_t blend(uint16_t bg, uint16_t fg, unsigned a)
{
  unsigned br = bg >> 11, bgc = (bg >> 5) & 63, bb = bg & 31;
  unsigned fr = fg >> 11, fgc = (fg >> 5) & 63, fb = fg & 31;
  unsigned r = (br * (15 - a) + fr * a) * 17 >> 8;
  unsigned g = (bgc * (15 - a) + fgc * a) * 17 >> 8;
  unsigned b = (bb * (15 - a) + fb * a) * 17 >> 8;
  return (uint16_t)((r << 11) | (g << 5) | b);
}
static void glyph(unsigned col, unsigned row, char c)
{
  if (col >= COLS || row >= ROWS || row < g_rowmin) return;
  if (c < 0x20 || c > 0x7e) c = '?';
  const uint8_t *g = &g_font16[(unsigned)(c - 0x20) * (FONT16_W * FONT16_H / 2)];
  volatile uint16_t *p = g_fb + row * FONT16_H * W + col * FONT16_W;
  for (unsigned y = 0; y < FONT16_H; y++, p += W)
    for (unsigned x = 0; x < FONT16_W; x += 2) {
      uint8_t v = *g++;
      p[x]     = blend(g_bg, g_fg, v >> 4);
      p[x + 1] = blend(g_bg, g_fg, v & 15);
    }
}
static __attribute__((unused)) void at(unsigned row, unsigned col) { g_row = row; g_col = col; }
static __attribute__((unused)) void putc_(char c) { glyph(g_col++, g_row, c); }
static __attribute__((unused)) void puts_(const char *s) { while (*s) putc_(*s++); }
static __attribute__((unused)) void hexn(uint32_t v, unsigned digits)
{
  while (digits--) putc_("0123456789abcdef"[(v >> (digits * 4)) & 15]);
}
static __attribute__((unused)) void hex(uint32_t v) { hexn(v, 8); }
static __attribute__((unused)) void dec(uint32_t v)
{
  char b[11]; unsigned i = 0;
  do { b[i++] = (char)('0' + v % 10); v /= 10; } while (v);
  while (i) putc_(b[--i]);
}
static __attribute__((unused)) void lab(const char *s, uint32_t v) { puts_(s); hex(v); putc_(' '); }
static __attribute__((unused)) void color(uint16_t fg) { g_fg = fg; }
static __attribute__((unused)) void clear(uint16_t bg)
{
  g_bg = bg;
  for (unsigned i = 0; i < W * H; i++) g_fb[i] = bg;
}

/* ---------- CP15 ---------- */
#define MRC(op1, crn, crm, op2) ({ uint32_t _v; \
  __asm__ volatile ("mrc p15, " #op1 ", %0, " #crn ", " #crm ", " #op2 : "=r"(_v)); _v; })

static void cache_sync(void)
{
  __asm__ volatile ("1: mrc p15, 0, r15, c7, c14, 3\n bne 1b\n"
                    "mov r0, #0\n mcr p15, 0, r0, c7, c10, 4\n mcr p15, 0, r0, c7, c5, 0"
                    ::: "r0", "cc", "memory");
}

/* ---------- exceptions ---------- */
#ifndef CONSOLE_CUSTOM_EXC        /* m5 defines its own exc_handler (boot-screen style) */
static const char *const exc_name[8] = {"RESET", "UNDEF", "SWI", "PREFETCH ABORT",
                                         "DATA ABORT", "RESERVED", "IRQ", "FIQ"};
void exc_handler(uint32_t type, uint32_t *f, uint32_t spsr)
{
  if (type == 4 && g_probe) { g_fault = 1; f[0] = 0xbadbad00; return; }
  if (!g_fb) for (;;) ;
  clear(0x6000);
  color(C_TEXT);
  at(1, 1); puts_("EXCEPTION: "); puts_(exc_name[type & 7]);
  at(3, 1); lab("pc ", f[13]); lab("spsr ", spsr);
  at(4, 1); lab("dfsr ", MRC(0, c5, c0, 0)); lab("ifsr ", MRC(0, c5, c0, 1)); lab("far ", MRC(0, c6, c0, 0));
  for (unsigned i = 0; i < 13; i++) {
    at(6 + i / 4, 1 + (i % 4) * 14);
    puts_("r"); dec(i); puts_(i < 10 ? "  " : " "); hex(f[i]);
  }
  for (;;) ;
}
#endif


/* ---------- timing ---------- */
static uint32_t ticks(void) { return REG32(TIMER_CNT); }          /* counts DOWN */
static void delay_us(uint32_t us)
{
  uint32_t t0 = ticks(), n = us * 13u / 4u;                       /* 3.25 ticks/us */
  while ((uint32_t)(t0 - ticks()) < n) ;
}

/* ---------- bring-up: framebuffer, MMU off, vectors ---------- */
static int sect_identity1(volatile uint32_t *l1, uint32_t mb)
{
  uint32_t d = l1[mb];
  return (d & 3) == 2 && (d >> 20) == mb;
}

/* Returns 0 if MMU was turned off, 1 if it was off already, -1 if left on (not identity). */
static int bringup_mmu_off(void)
{
  uint32_t c = MRC(0, c1, c0, 0);
  if (!(c & 1)) return 1;
  volatile uint32_t *l1 = (volatile uint32_t *)(uintptr_t)(MRC(0, c2, c0, 0) & ~0x3fffu);
  if (!sect_identity1(l1, 0x03f) || !sect_identity1(l1, 0x101) || !sect_identity1(l1, 0x102)) return -1;
  uint32_t d0 = l1[0];
  if ((d0 & 3) == 1) {
    if (!sect_identity1(l1, d0 >> 20)) return -1;
    volatile uint32_t *l2 = (volatile uint32_t *)(uintptr_t)(d0 & ~0x3ffu);
    for (uint32_t j = 0x60; j < 0x80; j++) {
      uint32_t e = l2[j], pa;
      if ((e & 3) == 2) pa = e & 0xfffff000u;
      else if ((e & 3) == 1) pa = (e & 0xffff0000u) + ((j & 15) << 12);
      else return -1;
      if (pa != j << 12) return -1;
    }
  } else if (!sect_identity1(l1, 0)) return -1;
  cache_sync();
  c &= ~(1u | 4u);
  __asm__ volatile ("mcr p15, 0, %0, c1, c0, 0\n nop\n nop\n nop\n"
                    "mov r0, #0\n mcr p15, 0, r0, c8, c7, 0" :: "r"(c) : "r0", "memory");
  return 0;
}

static int install_vectors(void)
{
  volatile uint32_t *v0 = (volatile uint32_t *)0;
  unsigned n = (unsigned)(vec_end - vec_start);
  for (unsigned i = 0; i < n; i++) v0[i] = vec_start[i];
  cache_sync();
  for (unsigned i = 0; i < n; i++) if (v0[i] != vec_start[i]) return 0;
  uint32_t c = MRC(0, c1, c0, 0);
  if (c & (1u << 13)) { c &= ~(1u << 13); __asm__ volatile ("mcr p15, 0, %0, c1, c0, 0" :: "r"(c) : "memory"); }
  return 1;
}

/* Framebuffer from the loader's LCD setup; spins (blank) if it isn't the known layout. */
static void bringup_fb(void)
{
  uint32_t addr = REG32(0x10120010), lcdc = REG32(0x1012001c);
  if ((addr != 0x03f80800 && addr != 0x03fc0400) || !(lcdc & 1) || ((lcdc >> 1) & 7) != 4)
    for (;;) { __asm__ volatile ("nop"); }
  g_fb = (volatile uint16_t *)(uintptr_t)addr;
  clear(C_BG);
}
#endif
