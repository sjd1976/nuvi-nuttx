/* Runs the real ldr.bin under qemu-arm (user mode) against a fake 350.
 * Peripheral pages are mapped READ-ONLY and only the active framebuffer is writable, so any
 * other write crashes. argv: ldr.bin out.raw portrait|landscape|badfb. Exits after ~1 s. */
#include <stdint.h>
static long sc(long n, long a, long b, long c, long d, long e, long f)
{
  register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c, r3 __asm__("r3") = d,
                r4 __asm__("r4") = e, r5 __asm__("r5") = f, r7 __asm__("r7") = n;
  __asm__ volatile ("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
  return r0;
}
static void die(int code) { sc(248, code, 0, 0, 0, 0, 0); for (;;) ; }
static void map(uint32_t a, uint32_t len)
{ if ((uint32_t)sc(192, (long)a, (long)len, 3, 0x32, -1, 0) != a) die(90); }
static void ro(uint32_t a) { if (sc(125, (long)a, 4096, 1, 0, 0, 0)) die(91); }
#define W32(a, v) (*(volatile uint32_t *)(a) = (v))
#define W16(a, v) (*(volatile uint16_t *)(a) = (v))
#ifndef FB
#define FB 0x11fb4fc0u
#define BADFB 0x11000000u
#endif
static const char *g_out; static int g_n;
static uint8_t altstack[16384] __attribute__((aligned(8)));
static void tick(int sig)
{
  (void)sig;
  sc(125, (long)0xfffbc000u, 4096, 3, 0, 0, 0);
  *(volatile uint32_t *)0xfffbc410u += 16384;
  sc(125, (long)0xfffbc000u, 4096, 1, 0, 0, 0);
  if (++g_n < 20) return;
  long fd = sc(5, (long)g_out, 01101, 0644, 0, 0, 0);
  sc(4, fd, (long)(FB + 32), 153600, 0, 0, 0);
  die(0);
}
__attribute__((naked)) static void restorer(void) { __asm__("mov r7, #119\n svc 0"); }
void cmain(uint32_t *sp)
{
  char **argv = (char **)(sp + 1);
  g_out = argv[2];
  char k = argv[3][0];
  map(0x10040000, 0x10000);
  long fd = sc(5, (long)argv[1], 0, 0, 0, 0, 0), n = sc(3, fd, 0x10040000, 0x10000, 0, 0, 0);
  if (n < 1000) die(92);
  if (sc(125, 0x10040000, 0x10000, 7, 0, 0, 0)) die(93);
  map(FB & ~4095u, 0x27000);
  static const uint32_t pg[] = {0xfffec000, 0xfffee000, 0xfffed000, 0xfffe0000, 0xfffbc000};
  for (unsigned i = 0; i < 5; i++) map(pg[i], 4096);
  W32(0xfffec000u, 0x81);
  W32(0xfffec004u, k == 'l' ? 319 : 239); W32(0xfffec008u, k == 'l' ? 239 : 319);
  uint32_t s = k == 'b' ? BADFB : FB, e = s + 0x2581e;
  W16(0xfffee3c8u, s); W16(0xfffee3cau, s >> 16); W16(0xfffee3ccu, e); W16(0xfffee3ceu, e >> 16);
  W32(0xfffed404u, 0x12345678);
  W16(FB, 0x4000);
  for (unsigned i = 0; i < 5; i++) ro(pg[i]);
  long ss[3] = {(long)altstack, 0, sizeof altstack};
  sc(186, (long)ss, 0, 0, 0, 0, 0);
  long sa[5] = {(long)tick, 0x0c000000, (long)restorer, 0, 0};   /* ONSTACK | RESTORER */
  if (sc(174, 14, (long)sa, 0, 8, 0, 0)) die(94);
  long it[4] = {0, 50000, 0, 50000};
  if (sc(104, 0, (long)it, 0, 0, 0, 0)) die(95);
  __asm__ volatile ("mov r12, #2\n bx %0" :: "r"(0x10040000) : "r12");
}
__attribute__((naked, section(".text.start"))) void _start(void) { __asm__("mov r0, sp\n bic sp, sp, #7\n bl cmain"); }
