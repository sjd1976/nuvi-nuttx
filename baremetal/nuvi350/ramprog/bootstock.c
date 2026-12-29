/* RAM-only chainloader test: verify LZ4-compressed stock Garmin 3.60 in RAM,
 * decompress to 0x10800000, detach USB, copy to 0x10040000 via an upper-RAM
 * trampoline (0x11e00000), and jump to 0x10040000. Zero flash writes.
 *
 * Command struct at 0x101ff000:
 *   +0x00: magic      0x424f4f54 ("BOOT")
 *   +0x04: comp_addr  (e.g. 0x11000000)
 *   +0x08: comp_len
 *   +0x0c: comp_crc32
 *   +0x10: raw_len    (e.g. 0x005587a0)
 *   +0x14: raw_crc32
 */
#include <stdint.h>
#include "../monitor/lz4.h"

#define R16(a)    (*(volatile uint16_t *)(uintptr_t)(a))
#define W16(a, v) (*(volatile uint16_t *)(uintptr_t)(a) = (uint16_t)(v))
#define R32(a)    (*(volatile uint32_t *)(uintptr_t)(a))
#define W32(a, v) (*(volatile uint32_t *)(uintptr_t)(a) = (uint32_t)(v))

#define CMD_ADDR   0x101ff000u
#define CMD_BOOT   0x424f4f54u
#define DECOMP_DST 0x10800000u
#define DECOMP_CAP 0x00780000u
#define STOCK_BASE 0x10040000u
#define TRAMP_ADDR 0x11e00000u
#define TIMER32K   0xfffbc410u
#define UDC_SC1    0xfffb4018u
#define OTG_CTRL   0xfffb040cu

struct api
{
  uint32_t version;
  void (*print)(const char *, int);
  uint32_t (*ticks)(void);
  uint32_t (*timer)(void);
  void (*poll)(void);
};

extern const uint32_t tramp_start[];
extern const uint32_t tramp_end[];

__asm__(
  ".text\n"
  ".align 2\n"
  ".global tramp_start\n"
  ".global tramp_end\n"
  "tramp_start:\n"
  "  msr cpsr_c, #0xd3\n"
  "  mov r4, r0\n"
  "  mov r5, r1\n"
  "  mov r6, r2\n"
  "  mov r7, r1\n"
  "1:\n"
  "  ldr r3, [r4], #4\n"
  "  str r3, [r5], #4\n"
  "  subs r6, r6, #1\n"
  "  bne 1b\n"
  "  mov r3, #0\n"
  "  mcr p15, 0, r3, c7, c5, 0\n"
  "  mov r8, #0\n"
  "  mov r9, #0\n"
  "  mov r10, #0\n"
  "  mov r11, #0\n"
  "  mov r12, #0\n"
  "  bx r7\n"
  "tramp_end:\n"
);

static const char g_hex[] = "0123456789abcdef";

static void puts_api(const struct api *a, const char *s)
{
  int n = 0;

  while (s[n])
    {
      n++;
    }

  a->print(s, n);
}

static void puthex(const struct api *a, uint32_t v)
{
  char b[8];
  int i;

  for (i = 0; i < 8; i++)
    {
      b[i] = g_hex[(v >> ((7 - i) * 4)) & 15];
    }

  a->print(b, 8);
}

static void putkv(const struct api *a, const char *k, uint32_t v)
{
  puts_api(a, k);
  puthex(a, v);
  puts_api(a, "\n");
}

static uint32_t crc32_buf(const uint8_t *p, uint32_t n)
{
  static const uint32_t t[16] =
  {
    0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
    0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
    0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
    0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
  };
  uint32_t c = 0xffffffffu;
  uint32_t i;

  for (i = 0; i < n; i++)
    {
      c ^= p[i];
      c = (c >> 4) ^ t[c & 15];
      c = (c >> 4) ^ t[c & 15];
    }

  return c ^ 0xffffffffu;
}

static void wait_ms(const struct api *a, uint32_t ms, int do_poll)
{
  uint32_t t0 = R32(TIMER32K);
  uint32_t ticks = (ms * 32768u) / 1000u;

  while (R32(TIMER32K) - t0 < ticks)
    {
      if (do_poll)
        {
          a->poll();
        }
    }
}

__attribute__((section(".text.first"))) uint32_t bootstock(const struct api *a)
{
  uint32_t magic = R32(CMD_ADDR + 0x00);
  uint32_t comp_addr = R32(CMD_ADDR + 0x04);
  uint32_t comp_len = R32(CMD_ADDR + 0x08);
  uint32_t comp_crc = R32(CMD_ADDR + 0x0c);
  uint32_t raw_len = R32(CMD_ADDR + 0x10);
  uint32_t raw_crc = R32(CMD_ADDR + 0x14);
  uint8_t *dst = (uint8_t *)(uintptr_t)DECOMP_DST;
  uint32_t got_crc, t0, dt, end_ptr, hwid_ptr, nwords, i;
  uint32_t *tramp_dst = (uint32_t *)(uintptr_t)TRAMP_ADDR;
  int out_len;
  void (*go)(uint32_t, uint32_t, uint32_t);

  puts_api(a, "bootstock (RAM only)\n");
  if (magic != CMD_BOOT || comp_len == 0 || raw_len == 0 ||
      raw_len > DECOMP_CAP)
    {
      puts_api(a, "bad cmd struct\n");
      return 1u;
    }

  got_crc = crc32_buf((const uint8_t *)(uintptr_t)comp_addr, comp_len);
  if (got_crc != comp_crc)
    {
      putkv(a, "comp crc mismatch: ", got_crc);
      return 2u;
    }

  puts_api(a, "comp crc ok\n");
  a->poll();

  t0 = R32(TIMER32K);
  out_len = lz4_decompress((const uint8_t *)(uintptr_t)comp_addr, comp_len,
                           dst, DECOMP_CAP);
  dt = R32(TIMER32K) - t0;
  if (out_len < 0 || (uint32_t)out_len != raw_len)
    {
      putkv(a, "lz4 fail: ", (uint32_t)out_len);
      return 3u;
    }

  putkv(a, "lz4 ok, ms=0x", (dt * 1000u) / 32768u);
  a->poll();

  got_crc = crc32_buf(dst, raw_len);
  if (got_crc != raw_crc)
    {
      putkv(a, "raw crc mismatch: ", got_crc);
      return 4u;
    }

  puts_api(a, "raw crc ok\n");

  if (R32(DECOMP_DST) != 0xea000002u)
    {
      puts_api(a, "bad entry word\n");
      return 5u;
    }

  end_ptr = R32(DECOMP_DST + 4);
  hwid_ptr = R32(DECOMP_DST + 8);
  if (end_ptr < STOCK_BASE || end_ptr - STOCK_BASE + 2 > raw_len ||
      R16(DECOMP_DST + (end_ptr - STOCK_BASE)) != 0xa55au)
    {
      puts_api(a, "bad 0xa55a marker\n");
      return 6u;
    }

  if (hwid_ptr < STOCK_BASE || hwid_ptr - STOCK_BASE + 2 > raw_len ||
      R16(DECOMP_DST + (hwid_ptr - STOCK_BASE)) != 660u)
    {
      puts_api(a, "bad hwid\n");
      return 7u;
    }

  puts_api(a, "jumping to stock 3.60...\n");
  wait_ms(a, 100, 1);

  /* Detach USB cleanly before handing over to stock Garmin */
  W16(UDC_SC1, 0);
  W32(OTG_CTRL, R32(OTG_CTRL) & ~0x00040000u);
  wait_ms(a, 100, 0);

  nwords = (uint32_t)(tramp_end - tramp_start);
  for (i = 0; i < nwords; i++)
    {
      tramp_dst[i] = tramp_start[i];
    }

  __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0) : "memory");
  go = (void (*)(uint32_t, uint32_t, uint32_t))(uintptr_t)TRAMP_ADDR;
  go(DECOMP_DST, STOCK_BASE, (raw_len + 3u) >> 2);
  return 0u;
}
