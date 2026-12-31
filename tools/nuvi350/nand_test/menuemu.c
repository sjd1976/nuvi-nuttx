/* Runs the real dual200.bin / dual350.bin (built with -DUNIT350) under qemu-arm (user mode) against a NAND image made by "test mknand".
 * Every NAND and peripheral access faults and is decoded here.  Any NAND command that is not a read ends the test.
 * argv: dual200.bin nand.img nuttx|garmin.   Exit: 42 / 43 = that program was started, 3 = the menu started nothing. */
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
static void done(int code) { sc(248, code, 0, 0, 0, 0, 0); for (;;) ; }
static void bad(const char *why, u32 v) { outx(why, v); done(1); }
#define NAND ((const u8 *)0x30000000)
#define NANDLEN (0x70u * 64 * 2112)
static u32 t32, idle, pages, naddr, row, col, garmin; static int data, seen; static u8 cmd, addr[5];
static u8 nand_rd(void)
{
#ifdef UNIT350
  static const u8 id[5] = {0xec, 0xd3, 0x51, 0x95, 0x58};
#else
  static const u8 id[5] = {0xad, 0xdc, 0x80, 0x95, 0xad};
#endif
  if (cmd == 0x70) return 0xc0;
  if (cmd == 0x90) return col < 5 ? id[col++] : 0;
  if (!data) bad("NAND read without a command ", cmd);
  if (col >= 2112 || row >= 0x70 * 64) bad("NAND read outside the page ", row << 12 | col);
  return NAND[row * 2112 + col++];
}
static void nand_wr(u32 o, u8 v)
{
  if (o == 4) { if (naddr < 5) addr[naddr++] = v; return; }
  if (o != 2) bad("NAND data written ", v);
  if (v == 0x00 && data == 1) { data = 2; cmd = v; return; }
  data = 0;
  switch (v) {
  case 0xff: break;
  case 0x70: if (cmd == 0x30) data = 1; break;
  case 0x90: case 0x00: naddr = 0; col = 0; break;
  case 0x30: if (naddr != 5) bad("NAND read with wrong address ", naddr);
    col = addr[0] | (u32)addr[1] << 8; row = addr[2] | (u32)addr[3] << 8 | (u32)addr[4] << 16; pages++; break;
  default: bad("NAND command that is not a read ", v);
  }
  cmd = v;
}
static int key(void)                             /* Garmin: a press stops the countdown, a short one selects, a long one starts */
{
  u32 ms = t32 / 33;
  return garmin && ((ms > 700 && ms < 900) || (ms > 1200 && ms < 1400) || ms > 1800);
}
static u32 mmio_rd(u32 a)
{
  switch (a) {
  case 0xfffbc410u: if (seen && ++idle > 40000) { outx("the menu started nothing; pages read ", pages); done(3); } return t32 += 64;
#ifdef UNIT350
  case 0xfffbe42cu: return key() ? 0 : 8;
  case 0xfffb0c14u: case 0xfffb0c30u: return 0xffffffffu;
#else
  case 0xfffbb42cu: return !key();
#endif
  case 0xfffb0404u: return 0x00030000u; case 0xfffb0408u: return 0x80000000u;
  case 0xfffb4080u: return 0x3001; case 0xfffb7810u: return 0x80;
  case 0xfffe6014u: return 1; case 0xfffe6018u: return 1; case 0xfffe6030u: return 8; case 0xfffe6024u: return 0x40; case 0xfffe10ecu: return 0x3a;
  }
  return 0;                                      /* also: no screen, so the menu draws nothing */
}
static void segv(int sig, u32 *info, u32 *uc)
{
  u32 *r = uc + 8, pc = r[15], a = info[3], i = *(volatile u32 *)pc, rd = (i >> 12) & 15; int w, ld = (i >> 20) & 1;
  if (sig == 4) { if ((i & 0x0f000010) != 0x0e000010) bad("illegal instruction at ", pc); r[15] = pc + 4; return; }   /* cache operation */
  if (a < 0xfffb0000u && (a < 0x0c000000u || a > 0x0c000007u)) { outx("memory fault, pc ", pc); bad("  address ", a); }
  if ((i & 0x0c000000) == 0x04000000) w = i & (1u << 22) ? 1 : 4;
  else if ((i & 0x0e0000f0) == 0x000000b0) w = 2;
  else { bad("unknown access instruction ", i); return; }
  if (!(i & (1u << 24)) || (i & (1u << 21))) bad("write-back access not handled ", i);
  if (a < 0x10000000u) {
    if (w != 1) bad("NAND access of wrong width ", a);
    idle = 0; seen = 1;
    if (ld) { if (a != 0x0c000000u) bad("NAND read at ", a); r[rd] = nand_rd(); } else nand_wr(a & 7, (u8)r[rd]);
  } else if (ld) r[rd] = mmio_rd(a);
  r[15] = pc + 4;
}
__attribute__((naked)) static void restorer(void) { __asm__("mov r7, #173\n svc 0"); }
static void map(u32 a, u32 len, long fd) { if ((u32)sc(192, (long)a, (long)len, fd < 0 ? 7 : 1, fd < 0 ? 0x32 : 0x12, fd, 0) != a) done(90); }
static u8 altstack[32768] __attribute__((aligned(8)));
void cmain(u32 *sp)
{
  char **argv = (char **)(sp + 1);
  garmin = argv[3][0] == 'g';
  map(0x10000000, 0x2000000, -1); map((u32)NAND, NANDLEN, sc(5, (long)argv[2], 0, 0, 0, 0, 0));
  if (sc(3, sc(5, (long)argv[1], 0, 0, 0, 0, 0), 0x10040000, 0x20000, 0, 0, 0) < 10000) done(92);
  long ss[3] = {(long)altstack, 0, sizeof altstack}; sc(186, (long)ss, 0, 0, 0, 0, 0);
  long sa[5] = {(long)segv, 0x0c000004, (long)restorer, 0, 0}; sc(174, 11, (long)sa, 0, 8, 0, 0); sc(174, 4, (long)sa, 0, 8, 0, 0);
  out(garmin ? "Garmin started\n" : "NuttX started\n");        /* the last line, unless something else follows */
  __asm__ volatile ("mov r12, #2\n bx %0" :: "r"(0x10040000) : "r12");
}
__attribute__((naked, section(".text.start"))) void _start(void) { __asm__("mov r0, sp\n bic sp, sp, #7\n bl cmain"); }
