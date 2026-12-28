/* Read-mostly probe: MPU timer 1 rate against the 32 kHz counter, its interrupt request bit, and
 * whether the watchdog takes a new load value (the watchdog is left stopped, its default restored). */
#include <stdint.h>
#define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void); uint32_t (*timer)(void); void (*poll)(void); };
static void show(const struct api *a, const char *s, uint32_t v)
{ char b[40]; int n = 0; while (*s) b[n++] = *s++; for (int i = 28; i >= 0; i -= 4) b[n++] = "0123456789abcdef"[(v >> i) & 15]; b[n++] = '\n'; a->print(b, n); }
static uint32_t edge(void) { uint32_t t = R32(0xfffbc410), n; while ((n = R32(0xfffbc410)) == t) ; return n; }
static void posted(void) { while (R32(0xfffeb034) & 0x1f) ; }
__attribute__((section(".text.first"))) uint32_t probe(const struct api *a)
{
  show(a, "t1 cntl ", R32(0xfffec500)); show(a, "t1 load ", R32(0xfffec504));
  show(a, "t2 cntl ", R32(0xfffec600)); show(a, "t3 cntl ", R32(0xfffec700)); show(a, "itr ", R32(0xfffecb00));
  R32(0xfffec500) = 0x20; R32(0xfffec504) = 0xffffffff; R32(0xfffec500) = 0x23;     /* clock on, auto reload, start */
  uint32_t t = edge(), c0 = R32(0xfffec508);
  while (R32(0xfffbc410) - t < 16384) ;
  uint32_t c1 = R32(0xfffec508);
  show(a, "ticks per 0.5 s ", c0 - c1);
  R32(0xfffec500) = 0x20; R32(0xfffec504) = 1000; R32(0xfffec500) = 0x23;
  t = edge(); while (R32(0xfffbc410) - t < 64) ;
  show(a, "itr with timer1 running ", R32(0xfffecb00));
  R32(0xfffec500) = 0x20; R32(0xfffecb00) = ~(1u << 26);
  show(a, "itr stopped+cleared ", R32(0xfffecb00));
  R32(0xfffeb048) = 0xaaaa; posted(); R32(0xfffeb048) = 0x5555; posted();
  R32(0xfffeb02c) = 0xfffe0000; posted(); show(a, "wdt ldr ", R32(0xfffeb02c));
  R32(0xfffeb030) = ~R32(0xfffeb030); posted(); t = edge(); while (R32(0xfffbc410) - t < 16) ;
  show(a, "wdt crr ", R32(0xfffeb028));
  show(a, "wdt crr again ", R32(0xfffeb028)); show(a, "arm_idlect2 ", R32(0xfffece08)); show(a, "sysst ", R32(0xfffece18));
  R32(0xfffeb02c) = 0xfff00000; posted();
  return 0;
}
