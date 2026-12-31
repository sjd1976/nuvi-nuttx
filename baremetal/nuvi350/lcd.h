/* nuvi 350 bare-metal screen: text and boxes in the framebuffer the stock loader left active.
 * No LCD or DMA register is ever written. Include from one .c file per image. */
#ifndef NUVI350_LCD_H
#define NUVI350_LCD_H
#include <stdint.h>
#include "../common/font.h"

#define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define R16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define LW 320
#define LH 240
#define LCDC      0xfffec000u     /* OMAP1 LCD controller */
#define LCD_DMA   0xfffee3c0u     /* OMAP1 LCD DMA channel, bank 1 start/end at +8..+0xe */
#define FB_BYTES  (32u + LW * LH * 2u)   /* 16-entry palette + pixels */
#define TIMER32K  0xfffbc410u     /* OMAP16xx 32 kHz sync counter */

#ifdef NUVI200
#define FB_ADDR_A 0x11f69f80u            /* nuvi 200, software 3.60 (320x240 scan) */
#else
#define FB_ADDR_A 0x11fda7e0u            /* nuvi 350, software 6.20 */
#endif

struct con { volatile uint16_t *px; int portrait; unsigned row, col; uint16_t fg; };

static __attribute__((unused)) void park(void) { for (;;) __asm__ volatile ("nop"); }

/* The 350's panel scans 240x320; logical (x,y) is stored transposed. */
static void pset(const struct con *c, unsigned x, unsigned y, uint16_t v)
{
  if (x >= LW || y >= LH) return;
  c->px[c->portrait ? x * LH + y : y * LW + x] = v;
}
static __attribute__((unused)) void rect(const struct con *c, unsigned x, unsigned y, unsigned w, unsigned h, uint16_t v)
{
  for (unsigned j = 0; j < h; j++) for (unsigned i = 0; i < w; i++) pset(c, x + i, y + j, v);
}
static void chr(struct con *c, char ch)
{
  if (ch < 0x20 || ch > 0x7e) ch = '?';
  const uint8_t *g = &g_font16[(unsigned)(ch - 0x20) * (FONT16_W * FONT16_H / 2)];
  for (unsigned y = 0; y < FONT16_H; y++)
    for (unsigned x = 0; x < FONT16_W; x += 2, g++) {
      pset(c, c->col * 8 + x,     c->row * 16 + y, (*g >> 4) > 6 ? c->fg : 0);
      pset(c, c->col * 8 + x + 1, c->row * 16 + y, (*g & 15) > 6 ? c->fg : 0);
    }
  c->col++;
}
static __attribute__((unused)) void str(struct con *c, const char *s) { while (*s) chr(c, *s++); }
static __attribute__((unused)) void hex(struct con *c, uint32_t v, unsigned n)
{
  while (n--) chr(c, "0123456789abcdef"[(v >> (n * 4)) & 15]);
}
static __attribute__((unused)) void at(struct con *c, unsigned row, unsigned col) { c->row = row; c->col = col; }


/* Use the active framebuffer only if it is exactly what the 6.20 loader sets up; 0 = unknown. */
static __attribute__((unused)) int lcd_open(struct con *c)
{
  uint32_t ctrl = R32(LCDC), t0 = R32(LCDC + 4), t1 = R32(LCDC + 8);
  uint32_t start = R16(LCD_DMA + 8)  | (uint32_t)R16(LCD_DMA + 10) << 16;
  uint32_t end   = R16(LCD_DMA + 12) | (uint32_t)R16(LCD_DMA + 14) << 16;
  unsigned ppl = (t0 & 0x3ff) + 1, lpp = (t1 & 0x3ff) + 1;
  if ((ctrl & 0x81) != 0x81 || (ctrl & 0x00300000)) return 0;
  if (!((ppl == 240 && lpp == 320) || (ppl == 320 && lpp == 240))) return 0;
  if ((start != FB_ADDR_A && start != 0x11fb4fc0u) || end - start != FB_BYTES - 2) return 0;
  c->px = (volatile uint16_t *)(uintptr_t)(start + 32);
  c->portrait = ppl == 240;
  c->row = c->col = 0; c->fg = 0xffff;
  return 1;
}
#endif
