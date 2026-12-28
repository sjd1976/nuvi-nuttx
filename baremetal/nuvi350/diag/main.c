/* nuvi 350 display test + hardware report. Runs from RAM only.
 * Writes: the framebuffer the loader left active, and its own stack. No peripheral register
 * and no storage is ever written. Leave it with RESET (behind the antenna), SD card removed.
 * Each report line prints its label before the read: if the unit hangs, the last label
 * on the screen names the read that failed. */
#include <stdint.h>
#include "../lcd.h"
#ifndef NAME
#define NAME "nuvi 350"
#endif


static uint32_t cp15_id(void)   { uint32_t v; __asm__ volatile ("mrc p15,0,%0,c0,c0,0" : "=r"(v)); return v; }
static uint32_t cp15_ctrl(void) { uint32_t v; __asm__ volatile ("mrc p15,0,%0,c1,c0,0" : "=r"(v)); return v; }
static uint32_t cp15_ttb(void)  { uint32_t v; __asm__ volatile ("mrc p15,0,%0,c2,c0,0" : "=r"(v)); return v; }

/* Push drawn pixels out to RAM. The loop form exists only on the ARM926. */
static void flush(int is926)
{
  if (!is926) return;
  __asm__ volatile ("1: mrc p15, 0, r15, c7, c10, 3\n bne 1b\n"
                    "mov r0, #0\n mcr p15, 0, r0, c7, c10, 4" ::: "r0", "cc", "memory");
}

static void item(struct con *c, int f, const char *name, uint32_t addr, int half)
{
  str(c, name); flush(f);
  hex(c, half ? R16(addr) : R32(addr), half ? 4 : 8);
  chr(c, ' '); flush(f);
}

void main(uint32_t mode, uint32_t cpsr, uint32_t lr, uint32_t sp)
{
  struct con con, *c = &con;
  uint32_t ctrl = R32(LCDC), t0 = R32(LCDC + 4), t1 = R32(LCDC + 8);
  uint32_t start = R16(LCD_DMA + 8)  | (uint32_t)R16(LCD_DMA + 10) << 16;
  uint32_t end   = R16(LCD_DMA + 12) | (uint32_t)R16(LCD_DMA + 14) << 16;
  unsigned ppl = (t0 & 0x3ff) + 1, lpp = (t1 & 0x3ff) + 1;

  /* Draw only into a buffer that is exactly what the 6.20 loader sets up. */
  if ((ctrl & 0x81) != 0x81 || (ctrl & 0x00300000)) park();
  if (!((ppl == 240 && lpp == 320) || (ppl == 320 && lpp == 240))) park();
#ifdef ANYFB
  /* nuvi 200, software 3.60: buffer address not known in advance. Take what the LCD DMA scans now if it lies
   * in SDRAM above this program and has the 16-bit palette mark. */
  if ((start & 1) || start < 0x10050000u || start > 0x12000000u - FB_BYTES) park();
  if ((R16(start) & 0x7000) != 0x4000) park();
#else
  if (start != 0x11fda7e0u && start != 0x11fb4fc0u) park();
#endif
  if (end - start != FB_BYTES - 2) park();

  c->px = (volatile uint16_t *)(uintptr_t)(start + 32);
  c->portrait = ppl == 240;
  c->fg = 0xffff;

  int priv = (cpsr & 0x1f) != 0x10, f926 = 0;
  uint32_t id = 0, cr = 0;
  if (priv) { id = cp15_id(); cr = cp15_ctrl(); f926 = ((id >> 4) & 0xfff) == 0x926; }

  rect(c, 0, 0, LW, LH, 0);
  at(c, 0, 2); c->fg = 0xffe0; str(c, NAME "  RAM display test 1"); c->fg = 0xffff;
  at(c, 1, 1); str(c, "mode "); hex(c, mode, 8); str(c, "  cpsr "); hex(c, cpsr, 8);
  at(c, 2, 1); str(c, "lr   "); hex(c, lr, 8);   str(c, "  sp   "); hex(c, sp, 8);
  at(c, 3, 1);
  if (priv) { str(c, "cpu  "); hex(c, id, 8); str(c, "  ctrl "); hex(c, cr, 8); }
  else str(c, "user mode: no cp15");
  at(c, 4, 1); str(c, "lcd "); hex(c, ctrl, 8); chr(c, ' '); hex(c, t0, 8); chr(c, ' '); hex(c, t1, 8);
  at(c, 5, 1); str(c, "fb  "); hex(c, start, 8); str(c, c->portrait ? " 240x320" : " 320x240");
  if (priv && (cr & 1)) {
    uint32_t l1 = cp15_ttb() & ~0x3fffu;
    at(c, 6, 1); str(c, "ttb "); hex(c, l1, 8); chr(c, ' '); flush(f926);
    if (l1 >= 0x10000000u && l1 < 0x12000000u) {
      hex(c, R32(l1 + 0x100 * 4), 8); chr(c, ' '); hex(c, R32(l1 + 0x11f * 4), 8);
    }
  }
  flush(f926);
  at(c, 7, 1); item(c, f926, "ckctl ", 0xfffece00u, 1); item(c, f926, "dpll ", 0xfffecf00u, 1);
               item(c, f926, "sysst ", 0xfffece18u, 1);
  at(c, 8, 1); item(c, f926, "sdram ", 0xfffecc20u, 0); item(c, f926, "id ", 0xfffed404u, 0);
  at(c, 9, 1); item(c, f926, "mir1 ", 0xfffecb04u, 0);  item(c, f926, "mir2 ", 0xfffe0004u, 0);
  at(c, 10, 1); item(c, f926, "32k ", TIMER32K, 0); str(c, "sec "); flush(f926);

  /* Colour order and orientation: labelled bars, a white frame, one red corner (top left). */
  static const struct { char n; uint16_t v; } bar[4] = {{'R', 0xf800}, {'G', 0x07e0}, {'B', 0x001f}, {'W', 0xffff}};
  for (unsigned i = 0; i < 4; i++) {
    at(c, 12, 5 + i * 9); chr(c, bar[i].n);
    rect(c, 16 + i * 74, 208, 66, 24, bar[i].v);
  }
  rect(c, 0, 0, LW, 1, 0xffff); rect(c, 0, LH - 1, LW, 1, 0xffff);
  rect(c, 0, 0, 1, LH, 0xffff); rect(c, LW - 1, 0, 1, LH, 0xffff);
  rect(c, 0, 0, 10, 10, 0xf800);
  flush(f926);

  for (uint32_t t = R32(TIMER32K), last = ~0u;;) {
    uint32_t s = (R32(TIMER32K) - t) >> 15;
    if (s != last) { last = s; at(c, 10, 19); hex(c, s, 4); flush(f926); }
  }
}
