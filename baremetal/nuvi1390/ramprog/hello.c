/* RAM program for the 1390 m5 monitor: nuvimon run hello.bin --addr 0x01000000.
 * Entry at the first byte (section .text.entry), called as f(api) in ARM state, returns a value.
 * Prints over USB through the monitor and draws a green bar across the top of the screen. */
#include <stdint.h>
struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void);
             uint32_t (*timer)(void); void (*poll)(void); };
static int len(const char *s) { int n = 0; while (s[n]) n++; return n; }
__attribute__((section(".text.entry"))) uint32_t entry(const struct api *a)
{
  static const char msg[] = "hello from RAM on the nuvi 1390\n";
  a->print(msg, len(msg));
  volatile uint16_t *fb = (volatile uint16_t *)(uintptr_t)*(volatile uint32_t *)0x10120010u;
  for (unsigned i = 0; i < 480 * 8; i++) fb[i] = 0x07e0;
  uint32_t t0 = a->timer();
  while (a->timer() - t0 < 3250000u / 2) a->poll();       /* 0.5 s, keeping USB alive */
  return 0x1390c0de;
}
