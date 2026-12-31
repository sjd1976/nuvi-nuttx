/* nuvi 350 USB RAM monitor "p4": same command protocol as the 1390's m5 (see
 * baremetal/nuvi1390/monitor/main.c), device 1209:0004, interface 0, EP1 OUT / EP1 IN, 64 bytes.
 *  V version | P peek32 | D dump | W write <= 52 | C crc32 | L stream load | X call | 'h' heartbeat every 2 s
 * st: 0 ok, 1 refused address, 2 alignment/width, 3 length, 6 outside the RAM window / already running,
 *     7 load timed out, 9 not supported (R: use the RESET button).
 * There is no abort handler yet (vectors sit in ROM while the MMU is off), so reads are limited to
 * RAM and the OMAP peripheral page range, without the USB controller itself.
 * At power-on it loads /NUTTX.IMG (nuvi 200: /NUVI200.IMG) from the SD card and starts it after 3 s (sdboot.h).  Any command from
 * the PC or the power button keeps the monitor; so does a missing or damaged file.
 * Writes: framebuffer, USB controller, RAM window, own image. No flash, clocks or power. */
#include "../lcd.h"
#ifdef NUVI200      /* nuvi 200 (HWID 660): own file and mark, the 350's /NUTTX.IMG drives other pins */
#ifdef DUALBOOT200
#define VERSION "nuvi200 d5 (dual-boot NAND, ECC, stream L)"
#else
#define TITLE "NUVI 200  LOADER p2"
#define VERSION "nuvi200 p2 (RAM only, stream L, SD boot)"
#endif
#define IMG_NAME83 "NUVI200 IMG"
#define IMG_NAME "NUVI200.IMG"
#define IMG_MAGIC0 0x3032564eu         /* "NV20" */
#define KEY_DOWN (!(R32(0xfffbb42cu) & 1))    /* power switch, GPIO3.0 */
#define RESETLINE "Garmin: card out, RESET (bottom)"
#else
#define TITLE "NUVI 350  LOADER p4"
#define VERSION "nuvi350 p4 (RAM only, stream L, SD boot)"
#define IMG_NAME83 "NUTTX   IMG"
#define IMG_NAME "NUTTX.IMG"
#define IMG_MAGIC0 0x3335564eu         /* "NV53" */
#define KEY_DOWN (!(R32(0xfffbe42cu) & 8))    /* power button, GPIO1.3 */
#define RESETLINE "Garmin: card out, RESET (antenna)"
#endif
#include "udc.h"
#include "sdboot.h"
#include "sdhost.h"
#ifdef DUALBOOT200
#include "lz4.h"
#include "nand_ro.h"
#endif

#define RAMWIN_LO 0x10100000u
#define RAMWIN_HI 0x11f00000u          /* framebuffers start at 0x11fb4fc0 */
#define SD_MAXLEN (0x11e00000u - RAMWIN_LO)
#ifndef DUALBOOT200
#define DIMC 0x8410
#define GOOD 0x07e0
#define WARN 0xfd20
#define BAD  0xf800
#endif

void *memset(void *d, int v, unsigned n) { volatile uint8_t *p = d; while (n--) *p++ = (uint8_t)v; return d; }
#ifdef DUALBOOT200
void *memcpy(void *d, const void *s, unsigned n) { volatile uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }
#endif

static struct con con;
static int privileged = 0, in_prog = 0;
#ifdef DUALBOOT200
static int have_lcd = 0, have_usb = 0;
#define W LW
#define H LH
#define FB (con.px)
#define BS_READY have_lcd
#include "bootscr200.h"
#define GOOD BS_OK
#define WARN BS_AMBER
#define BAD  BS_ERR
#endif
static uint32_t n_cmd = 0, t_start = 0, hb_last = 0;
static uint16_t hb_n = 0;

#ifdef DUALBOOT200
/* Row 2 = what is going on (large area), any other row = the status line under the bar. */
static void line(unsigned row, const char *t, uint16_t fg) { if (row == 2) s2_message(t, fg); else s2_status(t, fg); }
static void add(const char *t) { s2_add(t); }
static void addhex(uint32_t v, unsigned n) { s2_addhex(v, (int)n); }
#else
static void line(unsigned row, const char *s, uint16_t fg)
{
  rect(&con, 8, row * 16, LW - 16, 16, 0);
  at(&con, row, 1); con.fg = fg; str(&con, s);
}
static void add(const char *t) { str(&con, t); }
static void addhex(uint32_t v, unsigned n) { hex(&con, v, n); }
#endif
static void line_hex(unsigned row, const char *s, uint32_t v, uint16_t fg) { line(row, s, fg); addhex(v, 8); }

static void cache_sync(void)
{
  if (!privileged) return;
  __asm__ volatile ("1: mrc p15, 0, r15, c7, c14, 3\n bne 1b\n"
                    "mov r0, #0\n mcr p15, 0, r0, c7, c10, 4\n mcr p15, 0, r0, c7, c5, 0" ::: "r0", "cc", "memory");
}
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t crc32_buf(const volatile uint8_t *p, uint32_t n)
{
  static const uint32_t t[16] = {
    0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
    0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c };
  uint32_t c = ~0u;
  while (n--) { c ^= *p++; c = (c >> 4) ^ t[c & 15]; c = (c >> 4) ^ t[c & 15]; }
  return ~c;
}
static int in_ramwin(uint32_t a, uint32_t n) { return a >= RAMWIN_LO && a < RAMWIN_HI && n <= RAMWIN_HI - a; }
static int readable(uint32_t a, uint32_t n)
{
  if (a >= 0x10000000u && a < 0x12000000u) return n <= 0x12000000u - a;
  if (a < 0xfffb0000u || a >= 0xffff0000u || n > 0xffff0000u - a) return 0;
  return a + n <= 0xfffb4000u || a >= 0xfffb4800u;             /* USB controller: reads have side effects */
}

static void poll(void);
static void api_print(const char *s, int n)
{
  uint8_t b[64] = {'o', 0, 0, 0};
  while (n > 0) {
    int k = n > 60 ? 60 : n;
    for (int i = 0; i < k; i++) b[4 + i] = (uint8_t)s[i];
    ep1_send(b, 4 + (unsigned)k);
    s += k; n -= k;
  }
}
static uint32_t api_ticks(void) { return ticks() - t_start; }
struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void); uint32_t (*timer)(void); void (*poll)(void); };
static const struct api g_api = { 1, api_print, api_ticks, api_ticks, poll };

static uint32_t stream_load(uint8_t *d, uint32_t len)
{
  static uint8_t b[64];
  uint32_t got = 0, t0 = ticks();
  while (got < len && configured) {
    int n = ep1_recv(b);
    if (n >= 0) {
      for (int i = 0; i < n && got < len; i++) d[got++] = b[i];
      t0 = ticks();
    } else {
      ep0_poll();
      if (ticks() - t0 > 2 * TICK_HZ) break;
    }
  }
  return got;
}

/* Live rows: they stop changing if the monitor hangs, and keep the state it hung in. */
static void live(void)
{
#ifdef DUALBOOT200
  return;
#else
  static uint32_t last = 0;
  if (ticks() - last < TICK_HZ / 2) return;
  last = ticks();
  line_hex(12, "ALIVE ", (last - t_start) / TICK_HZ, 0xffff);
  str(&con, " s  dev "); hex(&con, DEVSTAT, 4);
  line(13, "att ", 0xffff); hex(&con, n_attach, 4);
  str(&con, " rst "); hex(&con, n_reset, 4);
  str(&con, " set "); hex(&con, n_setup, 4);
  str(&con, " cfg "); hex(&con, n_config, 4);
#endif
}

static void command(const uint8_t *c, unsigned n)
{
  uint8_t r[64] = {0};
  uint32_t addr = n >= 8 ? get32(c + 4) : 0, len = n >= 12 ? get32(c + 8) : 0;
  r[2] = c[2]; r[3] = c[3];
  put32(r + 4, addr);
  line_hex(14, "last ", n_cmd, WARN);                          /* drawn before the command runs */
  add(" "); addhex(c[0], 2); add(" "); addhex(addr, 8);
#ifdef DUALBOOT200
  n_cmd++;
#else
  if (n_cmd++ == 0) line(9, "LINK      nuvimon connected", GOOD);
#endif
  switch (c[0]) {
  case 'V': {
    static const char v[] = VERSION;
    r[0] = 'v';
    for (unsigned i = 0; i < sizeof v - 1; i++) r[4 + i] = (uint8_t)v[i];
    ep1_send(r, 4 + sizeof v - 1);
    return; }
  case 'P':
    r[0] = 'p';
    if (addr & 3) r[1] = 2; else if (!readable(addr, 4)) r[1] = 1; else put32(r + 8, R32(addr));
    ep1_send(r, 12);
    return;
  case 'D': {
    unsigned w = c[1] ? c[1] : 4;
    r[0] = 'd';
    if ((w != 1 && w != 2 && w != 4) || ((addr | len) & (w - 1))) r[1] = 2;
    else if (len == 0 || len > 65536) r[1] = 3;
    else if (!readable(addr, len)) r[1] = 1;
    if (r[1]) { ep1_send(r, 8); return; }
    while (len) {
      unsigned k = len > 56 ? 56 : len;
      put32(r + 4, addr);
      for (unsigned i = 0; i < k; i += w) {
        uint32_t v = w == 4 ? R32(addr + i) : w == 2 ? R16(addr + i) : *(volatile uint8_t *)(uintptr_t)(addr + i);
        for (unsigned b = 0; b < w; b++) r[8 + i + b] = (uint8_t)(v >> (8 * b));
      }
      if (!ep1_send(r, 8 + k)) return;
      addr += k; len -= k;
    }
    return; }
  case 'W':
    r[0] = 'w';
    if (n < 12 || len > 52 || len != n - 12) r[1] = 3;
    else if (!in_ramwin(addr, len)) r[1] = 6;
    else for (unsigned i = 0; i < len; i++) ((volatile uint8_t *)(uintptr_t)addr)[i] = c[12 + i];
    ep1_send(r, 8);
    return;
  case 'C':
    r[0] = 'c';
    if (!in_ramwin(addr, len)) r[1] = 6;
    else put32(r + 8, crc32_buf((const volatile uint8_t *)(uintptr_t)addr, len));
    ep1_send(r, 12);
    return;
  case 'L':
    r[0] = 'l';
    if (len == 0 || in_prog || !in_ramwin(addr, len)) { r[1] = 6; ep1_send(r, 8); return; }
    ep1_send(r, 8);
    line_hex(10, "LOADING   ", len, WARN);
    uint32_t got = stream_load((uint8_t *)(uintptr_t)addr, len);
    r[1] = got == len ? 0x80 : 7;
    put32(r + 4, got);
    put32(r + 8, crc32_buf((const volatile uint8_t *)(uintptr_t)addr, got));
    ep1_send(r, 12);
    line_hex(10, got == len ? "LOADED    " : "LOAD CUT  ", got, got == len ? GOOD : BAD);
    return;
  case 'X':
    r[0] = 'x';
    if (in_prog || (addr & 3) || !in_ramwin(addr, 4)) { r[1] = 6; ep1_send(r, 8); return; }
    ep1_send(r, 8);
    cache_sync();
    line_hex(11, "RUNNING   ", addr, WARN);
    in_prog = 1;
    uint32_t ret = ((uint32_t (*)(const struct api *))(uintptr_t)addr)(&g_api);
    in_prog = 0;
    line_hex(11, "RETURNED  ", ret, GOOD);
    r[1] = 0x80; put32(r + 4, ret);
    ep1_send(r, 8);
    return;
  case 'R': r[0] = 'r'; r[1] = 9; ep1_send(r, 8); return;
  default:  r[0] = '?'; r[1] = 0xff; ep1_send(r, 4); return;
  }
}

#ifdef DUALBOOT200
static void usb_row(void)
{
  if (s2_menu) return;
  s2_row(4, "USB", !have_usb ? "not available" : n_config ? "ready, 1209:0004" : "waiting for a PC", !have_usb ? WARN : n_config ? GOOD : BS_DIM);
}
#endif

/* One pass of the monitor; RAM programs call it as api->poll(). */
static void poll(void)
{
  static unsigned seen_reset = 0, seen_setup = 0, seen_config = 0;
#ifdef DUALBOOT200
  if (!have_usb) return;
#endif
  ep0_poll();
  udc_watch();
  live();
#ifdef DUALBOOT200
  if (n_reset && !seen_reset)   { seen_reset = 1; }
  if (n_setup && !seen_setup)   { seen_setup = 1; }
  if (n_config && !seen_config) { seen_config = 1; usb_row(); }
#else
  if (n_reset && !seen_reset)   { seen_reset = 1;  line(6, "RESET     host found the port", GOOD); }
  if (n_setup && !seen_setup)   { seen_setup = 1;  line(7, "SETUP     host is asking", GOOD); }
  if (n_config && !seen_config) { seen_config = 1; line(8, "CONFIG    ready, 1209:0004", GOOD); }
#endif
  if (!configured) return;
  uint8_t c[64];
  int n = ep1_recv(c);
  /* 0xf5 = network packet still in flight from an ESP32 or PC: not a command, must not stop the countdown */
  if (n >= 4 && c[0] != 0xf5) command(c, (unsigned)n);
  if (ticks() - hb_last > 2 * TICK_HZ && ep1_tx_idle()) {     /* nobody reading: skip, do not wait */
    uint8_t h[8] = {'h', 0, (uint8_t)hb_n, (uint8_t)(hb_n >> 8)};
    hb_last = ticks();
    put32(h + 4, hb_last - t_start);
    if (ep1_send(h, 8)) hb_n++;
  }
}

#ifdef DUALBOOT200
static void wait_ms(uint32_t ms, int do_poll)
{
  uint32_t t0 = ticks();
  uint32_t target = (ms * TICK_HZ) / 1000u;
  while (ticks() - t0 < target)
    if (do_poll) poll();
}
#endif

/* Load while USB is served.  Returns only if NuttX is not started. */
static void sdboot(void)
{
  static struct file f;
  static union { struct imghdr h; uint8_t b[512]; } hd;
  static const char *const why[] = { "", "no card", "no FAT32 card", "no " IMG_NAME " on the card", "card read error",
                                     IMG_NAME " is not valid", IMG_NAME " is damaged", "stopped" };
  uint32_t t0 = ticks(), done = 0, last = ~0u;
  unsigned n;
  int e = sd_open() ? 1 : find_file(IMG_NAME83, &f);
  if (!e && (n = read_next(&f, hd.b, 1)) != 1) e = 4;
  if (!e && (hd.h.magic0 != IMG_MAGIC0 || hd.h.magic1 != IMG_MAGIC1 || hd.h.addr != RAMWIN_LO || !hd.h.len ||
             hd.h.len > SD_MAXLEN || f.size < 512 || f.size - 512 < hd.h.len)) e = 5;
  if (!e) {
    char v[45];
    for (int i = 0; i < 44; i++) v[i] = hd.h.version[i] >= 32 && hd.h.version[i] < 127 ? hd.h.version[i] : 0;
    v[44] = 0; v[34] = 0;
    line(3, v, 0xffff);
  }
  while (!e && done < hd.h.len) {
    uint32_t left = (hd.h.len - done + 511) / 512;
    n = read_next(&f, (uint8_t *)(uintptr_t)(RAMWIN_LO + done), left < 64 ? left : 64);
    if (!n) e = 4;
    done += n * 512;
    if (done / 65536 != last) { last = done / 65536; line_hex(2, "SD card   loading ", done, WARN); }
    poll();
    if (n_cmd || KEY_DOWN) e = 7;
  }
  if (!e && crc32_buf((const volatile uint8_t *)(uintptr_t)RAMWIN_LO, hd.h.len) != hd.h.crc) e = 6;
  if (!e) line(2, "SD card   NuttX starts", GOOD);
  while (!e && ticks() - t0 < 3 * TICK_HZ) {
    poll();
    if (n_cmd || KEY_DOWN) e = 7;
  }
  if (e) {
#ifdef DUALBOOT200
    line(2, "SD card   ", e == 7 ? WARN : BAD); add(why[e]);
    wait_ms(2000u, 1);
#else
    line(2, "SD card   ", e == 7 ? WARN : BAD); add(why[e]);
#endif
    return;
  }
  cache_sync();
  ((uint32_t (*)(const struct api *))(uintptr_t)RAMWIN_LO)(&g_api);
}

#ifdef NUVI200
/* With a PC connected a real reset ends in the stock USB drive mode.  Leave a copy of this image where NuttX looks for
 * it on `reboot` (OMAP_WARM_BASE in chip.h).  First thing in main(), while the data is still as loaded. */
static void keep_copy(void)
{
  extern uint32_t _start[], image_end[];
  volatile uint32_t *w = (volatile uint32_t *)0x11e60000u;
  uint32_t n = (uint32_t)(image_end - _start) + 1;
  w[0] = 0;
  for (uint32_t i = 0; i < n; i++) w[2 + i] = _start[i];
  w[1] = n * 4;
  w[0] = 0x4d524157u;
}
#endif

#ifdef DUALBOOT200
#define W16(a, v) (*(volatile uint16_t *)(uintptr_t)(a) = (uint16_t)(v))
#define W32(a, v) (*(volatile uint32_t *)(uintptr_t)(a) = (uint32_t)(v))

#define G1_BASE       0xfffbe400u
#define G3_BASE       0xfffbb400u
#define GPIO_OUT_CLR  0xb0u
#define GPIO_OUT_SET  0xf0u
#define GPIO_DIR      0x34u
#define G1_TS_PINS    ((1u << 4) | (1u << 15))
#define G3_TS_PINS    ((1u << 1) | (1u << 2) | (1u << 3))

#define ADC_SYSST     0xfffe6014u
#define ADC_STAT      0xfffe6018u
#define ADC_CMD       0xfffe6020u
#define ADC_DATA      0xfffe6034u
#define TS_MIN        50
#define TS_RPLATE     400
#define TS_RMAX       1000
#define TS_TOL        16
#define TS_ZIN        3

#define SLOT_A_BLK    0x18u            /* region 0x0e offset 0x020000 */
#define SLOT_B_BLK    0x2fu            /* region 0x0e offset 0x300000 */
#define COMP_BUF      0x11000000u
#define NUTTX_LOAD    0x10100000u
#define GARMIN_DECOMP 0x10800000u
#define GARMIN_CAP    0x00780000u
#define STOCK_BASE    0x10040000u
#define TRAMP_ADDR    0x11e00000u

struct slot_hdr
{
  char magic[8];
  uint32_t version;
  uint32_t flags;
  uint32_t load_addr;
  uint32_t raw_len;
  uint32_t raw_crc32;
  uint32_t comp_len;
  uint32_t comp_crc32;
  char label[28];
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

static int ts_pins_ready(void)
{
  return (R16(ADC_SYSST) & 1u) != 0u &&
         (R32(G1_BASE + GPIO_DIR) & G1_TS_PINS) == 0u &&
         (R32(G3_BASE + GPIO_DIR) & G3_TS_PINS) == 0u;
}

static void ts_mode(int mode)
{
  uint32_t g1 = 0, g3 = 0;

  if (mode == 0)
    g3 = (1u << 1) | (1u << 2);
  else if (mode == 1)
    g1 = (1u << 4) | (1u << 15);
  else
    {
      g1 = 1u << 15;
      g3 = 1u << 1;
    }

  W32(G3_BASE + GPIO_OUT_CLR, G3_TS_PINS & ~g3);
  W32(G1_BASE + GPIO_OUT_CLR, G1_TS_PINS & ~g1);
  W32(G1_BASE + GPIO_OUT_SET, g1);
  W32(G3_BASE + GPIO_OUT_SET, g3);
  wait_ticks(5u);                      /* ~152 us >= 130 us settle */
}

static int ts_adc_read(int input)
{
  (void)R16(ADC_DATA);
  W16(ADC_CMD, (uint16_t)(0x8000u | ((unsigned)input << 12)));
  for (int i = 0; i < 20000; i++)
    if (R16(ADC_STAT) & 1u)
      return (int)(R16(ADC_DATA) & 0x3ffu);
  return -1;
}

/* 0 = released, 1 = pressed at *sx,*sy, -1 = pressed, but the position is not trusted */
static int ts_sample(int *sx, int *sy)
{
  static const int32_t cal[6] =
  {
    141, 28824, -4256974, -24245, 36, 20179210
  };
  int x1, x2, x3, y1, y2, zf, zn, r = -1;
  int32_t x, y, px, py;

  x1 = ts_adc_read(0);
  if (x1 <= TS_MIN) return 0;

  x2 = ts_adc_read(0);
  ts_mode(1);
  y1 = ts_adc_read(1);
  y2 = ts_adc_read(1);
  ts_mode(2);
  zf = ts_adc_read(TS_ZIN);
  zn = ts_adc_read(1);
  ts_mode(0);
  x3 = ts_adc_read(0);

  if (zf > 0 && y2 > TS_MIN)
    r = (zn - zf) * TS_RPLATE / zf * y2 / 1024;

  if (x3 <= TS_MIN || y1 <= TS_MIN || y2 <= TS_MIN || r < 0 || r >= TS_RMAX)
    return -1;
  if (x1 - x2 > TS_TOL || x2 - x1 > TS_TOL ||
      x1 - x3 > TS_TOL || x3 - x1 > TS_TOL ||
      y1 - y2 > TS_TOL || y2 - y1 > TS_TOL)
    return -1;

  x = (x1 + x2) / 2;
  y = (y1 + y2) / 2;
  px = (int32_t)(((int64_t)cal[0] * x + (int64_t)cal[1] * y + cal[2]) >> 16);
  py = (int32_t)(((int64_t)cal[3] * x + (int64_t)cal[4] * y + cal[5]) >> 16);
  *sx = px < 0 ? 0 : px >= (int)LW ? (int)LW - 1 : px;
  *sy = py < 0 ? 0 : py >= (int)LH ? (int)LH - 1 : py;
  return 1;
}

static void hw_cold_init(void)
{
  /* 1. Backlight (Timer 3 at 0xfffb2400): 70% PWM if boot block left it stopped. */
  if (R32(0xfffb242cu) == (uint32_t)-60000u &&
      (R32(0xfffb2424u) & 1u) == 0u &&
      R32(0xfffb2424u) != 0x18e2u)
    {
      W32(0xfffb242cu, (uint32_t)-60000u);
      W32(0xfffb2438u, (uint32_t)-18000u);
      W32(0xfffb2428u, 0xfffffffeu);
      for (int i = 0; i < 1000 && (R32(0xfffb2434u) & 0x1fu) != 0u; i++) ;
      W32(0xfffb2424u, 0x1863u);
    }

  /* 2. Touch ADC (0xfffe6000): exact sequence from stock 3.60. */
  if ((R16(0xfffe6030u) & 8u) == 0u ||
      R16(0xfffe6024u) != 0x40u ||
      (R32(0xfffe10ecu) & 0x3fu) != 0x3au)
    {
      W16(0xfffe6010u, 2u);
      for (int i = 0; i < 200000 && (R16(ADC_SYSST) & 1u) == 0u; i++) ;
      W16(0xfffe601cu, (uint16_t)(R16(0xfffe601cu) & ~3u));
      W16(0xfffe6030u, (uint16_t)(R16(0xfffe6030u) | 8u));
      (void)R16(ADC_DATA);
      W16(0xfffe6024u, 0x40u);
      W32(0xfffe10ecu, (R32(0xfffe10ecu) & ~0x3fu) | 0x3au);
    }
  if ((R32(G1_BASE + GPIO_DIR) & G1_TS_PINS) == 0u &&
      (R32(G3_BASE + GPIO_DIR) & G3_TS_PINS) == 0u)
    ts_mode(0);

  /* 3. USB OTG + EP0 (0xfffb0400 / 0xfffb4000): exact sequence from boot block. */
  if ((OTG_SYSCON1 & 0x00070000u) != 0x00030000u ||
      !(OTG_SYSCON2 & 0x80000000u) ||
      EP_RXCFG(0) != 0x3001u)
    {
      W16(0xfffb0404u, 2u);
      for (int i = 0; i < 200000 && !(R16(0xfffb0404u) & 4u); i++) ;
      wait_ticks(TICK_HZ / 1000u + 1u);
      W32(0xfffe1080u, R32(0xfffe1080u) | (1u << 17));
      W32(0xfffb0404u, 0x00030000u);
      W32(0xfffb0408u, 0xc0000000u);
      W32(0xfffb040cu, R32(0xfffb040cu) | 0x00040000u);
      SYSCON1 = 0;
      EP_RXCFG(0) = 0x3001u;
    }
}

static int magic_eq(const char a[8], const char *b)
{
  for (int i = 0; i < 8; i++)
    if (a[i] != b[i]) return 0;
  return 1;
}

static void show_progress(uint32_t done, uint32_t total)
{
  static uint32_t last = ~0u;
  if (total && done >> 14 != last) { last = done >> 14; s2_bar(done, total, GOOD); }
  poll();
}

static void show_ecc(void)
{
  if (!nand_ro_fixed && !nand_ro_bad) return;
  line_hex(13, "bits corrected ", nand_ro_fixed, WARN);
  if (nand_ro_bad) { add(" bad "); addhex(nand_ro_bad, 4); }
}

/* Why the last start failed: shown under the menu that comes back. */
static const char *boot_err;

static int boot_nuttx(void)
{
  static struct nand_geom g;
  static struct slot_hdr h;
  int out_len;

  line(2, "NuttX: checking NAND slot...", WARN);
  if (nand_ro_init(&g) != 0 ||
      nand_ro_read(&g, SLOT_A_BLK, 0, (uint8_t *)&h, sizeof(h), 0) != 0 ||
      !magic_eq(h.magic, "NV20NUTX"))
    {
      line(2, "No NuttX in the flash, trying SD ...", WARN);
      sdboot();
      boot_err = "no NuttX in the flash or on SD";
      return -1;
    }

  if (h.flags != 1u || h.load_addr != NUTTX_LOAD ||
      h.comp_len == 0u || h.comp_len > 0x002d0000u ||
      h.raw_len == 0u || h.raw_len > 0x00800000u)
    {
      boot_err = "bad NuttX slot header";
      return -2;
    }

  line(2, "NuttX: reading NAND...", WARN);
  if (nand_ro_read(&g, SLOT_A_BLK, sizeof(h),
                   (uint8_t *)(uintptr_t)COMP_BUF, h.comp_len, show_progress) != 0)
    {
      boot_err = "NuttX NAND read failed";
      return -3;
    }

  show_ecc();

  if (crc32_buf((const volatile uint8_t *)(uintptr_t)COMP_BUF, h.comp_len) != h.comp_crc32)
    {
      boot_err = "NuttX in the flash is damaged";
      return -4;
    }

  line(2, "NuttX: decompressing...", WARN);
  poll();
  out_len = lz4_decompress((const uint8_t *)(uintptr_t)COMP_BUF, h.comp_len,
                           (uint8_t *)(uintptr_t)NUTTX_LOAD, 0x00800000u);
  if (out_len < 0 || (uint32_t)out_len != h.raw_len)
    {
      boot_err = "NuttX LZ4 failed";
      return -5;
    }

  if (crc32_buf((const volatile uint8_t *)(uintptr_t)NUTTX_LOAD, h.raw_len) != h.raw_crc32 ||
      (R32(NUTTX_LOAD) >> 28) != 0xeu)
    {
      boot_err = "NuttX raw CRC/entry bad";
      return -6;
    }

  if (ts_pins_ready()) ts_mode(0);
  line(2, "Starting NuttX...", GOOD);
  cache_sync();
  ((uint32_t (*)(const struct api *))(uintptr_t)NUTTX_LOAD)(&g_api);
  return 0;
}

static int boot_garmin(void)
{
  static struct nand_geom g;
  static struct slot_hdr h;
  uint32_t end_ptr, hwid_ptr, nwords;
  uint32_t *tramp_dst = (uint32_t *)(uintptr_t)TRAMP_ADDR;
  int out_len;
  void (*go)(uint32_t, uint32_t, uint32_t);

  line(2, "Garmin: checking NAND slot...", WARN);
  if (nand_ro_init(&g) != 0 ||
      nand_ro_read(&g, SLOT_B_BLK, 0, (uint8_t *)&h, sizeof(h), 0) != 0 ||
      !magic_eq(h.magic, "NV20GARM"))
    {
      boot_err = "Garmin slot missing";
      return -1;
    }

  if (h.flags != 1u || h.load_addr != STOCK_BASE ||
      h.comp_len == 0u || h.comp_len > 0x003d0000u ||
      h.raw_len == 0u || h.raw_len > GARMIN_CAP)
    {
      boot_err = "bad Garmin slot header";
      return -2;
    }

  line(2, "Garmin: reading NAND...", WARN);
  if (nand_ro_read(&g, SLOT_B_BLK, sizeof(h),
                   (uint8_t *)(uintptr_t)COMP_BUF, h.comp_len, show_progress) != 0)
    {
      boot_err = "Garmin NAND read failed";
      return -3;
    }

  show_ecc();

  if (crc32_buf((const volatile uint8_t *)(uintptr_t)COMP_BUF, h.comp_len) != h.comp_crc32)
    {
      boot_err = "Garmin in the flash is damaged";
      return -4;
    }

  line(2, "Garmin: decompressing...", WARN);
  poll();
  out_len = lz4_decompress((const uint8_t *)(uintptr_t)COMP_BUF, h.comp_len,
                           (uint8_t *)(uintptr_t)GARMIN_DECOMP, GARMIN_CAP);
  if (out_len < 0 || (uint32_t)out_len != h.raw_len)
    {
      boot_err = "Garmin LZ4 failed";
      return -5;
    }

  if (crc32_buf((const volatile uint8_t *)(uintptr_t)GARMIN_DECOMP, h.raw_len) != h.raw_crc32)
    {
      boot_err = "Garmin raw CRC mismatch";
      return -6;
    }

  if (R32(GARMIN_DECOMP) != 0xea000002u)
    {
      boot_err = "Garmin bad entry word";
      return -7;
    }

  end_ptr = R32(GARMIN_DECOMP + 4u);
  hwid_ptr = R32(GARMIN_DECOMP + 8u);
  if (end_ptr < STOCK_BASE || end_ptr - STOCK_BASE + 2u > h.raw_len ||
      R16(GARMIN_DECOMP + (end_ptr - STOCK_BASE)) != 0xa55au)
    {
      boot_err = "Garmin bad 0xa55a marker";
      return -8;
    }

  if (hwid_ptr < STOCK_BASE || hwid_ptr - STOCK_BASE + 2u > h.raw_len ||
      R16(GARMIN_DECOMP + (hwid_ptr - STOCK_BASE)) != 660u)
    {
      boot_err = "Garmin bad HWID";
      return -9;
    }

  line(2, "Starting Garmin 3.60...", GOOD);
  wait_ms(100u, 1);

  /* Detach USB cleanly before handing over to stock Garmin. */
  SYSCON1 = 0;
  W32(0xfffb040cu, R32(0xfffb040cu) & ~0x00040000u);
  wait_ms(100u, 0);

  nwords = (uint32_t)(tramp_end - tramp_start);
  for (uint32_t i = 0; i < nwords; i++)
    tramp_dst[i] = tramp_start[i];

  __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0) : "memory");
  go = (void (*)(uint32_t, uint32_t, uint32_t))(uintptr_t)TRAMP_ADDR;
  go(GARMIN_DECOMP, STOCK_BASE, (h.raw_len + 3u) >> 2);
  return 0;
}

/* ---- start screen, menu, monitor (state machine: common/dualboot.h, shared with the 1390) ---- */
static uint32_t slot_len[2];                       /* packed bytes in slot A / slot B, 0 = nothing usable there */
static struct db_pen pen;

/* Only for the screen: boot_nuttx() and boot_garmin() make their own, complete checks. */
static void look_at_slots(void)
{
  static struct nand_geom g;
  static struct slot_hdr h;
  if (nand_ro_init(&g) != 0) return;
  for (int i = 0; i < 2; i++)
    if (nand_ro_read(&g, i ? SLOT_B_BLK : SLOT_A_BLK, 0, (uint8_t *)&h, sizeof(h), 0) == 0 &&
        magic_eq(h.magic, i ? "NV20GARM" : "NV20NUTX") && h.flags == 1u && h.comp_len <= 0x003d0000u)
      slot_len[i] = h.comp_len;
}

static void draw_home(void)
{
  s2_home("BOOT MONITOR d5", slot_len[0], slot_len[1], "", BS_DIM);
  usb_row();
}

/* The switch that turned the unit on may still be held: it counts only after it was released once. */
static int key_now(void)
{
  static int armed = 0;
  int k = KEY_DOWN;
  if (!k) armed = 1;
  return armed && k;
}

/* at most every 25 ms; PEN_NONE without touch */
static int pen_poll(void)
{
  static uint32_t last = 0;
  int x = 0, y = 0, r;
  if (ticks() - last < TICK_HZ / 40u || !ts_pins_ready()) return PEN_NONE;
  last = ticks();
  r = ts_sample(&x, &y);
  return db_pen_step(&pen, r != 0, r == 1, x, y);
}

static uint32_t ms_since(uint32_t t0)              /* good for 36 h */
{
  uint32_t d = ticks() - t0;
  return (d >> 15) * 1000u + (((d & 32767u) * 1000u) >> 15);
}

/* Countdown and menu.  Returns ACT_MON_* when we are to stay in the monitor. */
static int boot_ui(int from_monitor)
{
  struct db_menu m;
  uint32_t t0 = ticks(), last_ms = 0, cmd0 = n_cmd, drawn = ~0u;
  int stock = slot_len[1] ? STOCK_READY : STOCK_NONE;

  db_menu_init(&m, 0, 1, from_monitor, key_now());
  if (!from_monitor) s2_prompt();
  for (;;)
    {
      uint32_t ms;
      int act;

      poll();
      ms = ms_since(t0);
      if (ms - last_ms < 10u) continue;
      last_ms = ms;
      {
        int p = pen_poll();
        struct db_in in = { ms, key_now(), p, pen.x, pen.y, pen.x0, pen.y0, n_cmd != cmd0, stock, 0 };
        act = db_menu_step(&m, &in);
      }

      if (act == ACT_OS || act == ACT_STOCK)
        {
          boot_err = "it did not start";
          s2_status("", BS_DIM);
          if (act == ACT_OS) boot_nuttx(); else boot_garmin();
          /* back = refused: say why, under the menu */
          cmd0 = n_cmd;
          db_menu_open(&m, ms_since(t0));
          s2_menu = 1; bs_menu_frame(); s2_status(boot_err, BAD);
          drawn = ~0u;
          continue;
        }
      if (act != ACT_NONE)
        {
          draw_home();
          s2_monitor(act == ACT_MON_HOST ? "a PC is connected" : act == ACT_MON_KEY ? "switch held: NuttX not started" : "waiting for a PC");
          return act;
        }

      if (m.state == ST_COUNTDOWN)
        {
          uint32_t left = ms < DB_COUNTDOWN_MS ? DB_COUNTDOWN_MS - ms : 0u;
          if (left / 100u != drawn) { drawn = left / 100u; s2_countdown(left, DB_COUNTDOWN_MS); }
          continue;
        }
      if (!s2_menu) { s2_menu = 1; bs_menu_frame(); drawn = ~0u; }
      if ((uint32_t)(m.sel | m.confirm << 8) != drawn)
        {
          drawn = (uint32_t)(m.sel | m.confirm << 8);
          bs_menu_entries(m.sel, 1, stock == STOCK_READY, stock == STOCK_READY ? "original software" : "not found", 0, m.confirm);
        }
    }
}

#define MON_TOUCH_S 180u
static void dualboot_loop(int warm)
{
  uint32_t cmds, busy, since;
  int key = 1;
  /* after `reboot` in NuttX: straight to the menu.  A monitor chosen by touch, with no PC, must not empty the battery. */
  int unasked = boot_ui(warm) == ACT_MON_MENU;

  if (unasked) s2_status("NuttX starts in 3 min without a PC", BS_HOST);
  cmds = n_cmd; busy = since = ticks();
  for (;;)
    {
      int k, open;
      poll();
      if (n_cmd != cmds) { cmds = n_cmd; busy = ticks(); key = 1; unasked = 0; }
      if (unasked && ticks() - since > MON_TOUCH_S * TICK_HZ) { unasked = 0; s2_status("", BS_DIM); boot_nuttx(); s2_status(boot_err, BAD); }
      if (ticks() - busy < TICK_HZ / 2u) continue;           /* hands off while a PC is working with us */
      k = key_now();
      open = pen_poll() == PEN_TAP || (k && !key);
      key = k;
      if (open)
        {
          unasked = boot_ui(1) == ACT_MON_MENU;
          if (unasked) s2_status("NuttX starts in 3 min without a PC", BS_HOST);
          cmds = n_cmd; busy = since = ticks(); key = 1;
        }
    }
}
#endif /* DUALBOOT200 */

void main(uint32_t cpsr, uint32_t entry_r12)
{
#ifdef NUVI200
  keep_copy();
#endif
  privileged = (cpsr & 0x1f) != 0x10;
#ifdef DUALBOOT200
  hw_cold_init();
  have_lcd = lcd_open(&con) && !con.portrait;
  t_start = hb_last = ticks();
  have_usb = (udc_start() == 0);
  look_at_slots();
  draw_home();
  {
    int warm = (entry_r12 == 12u && R32(0x11e42014u) == 1u);
    if (warm) W32(0x11e42014u, 0u);
    dualboot_loop(warm);
  }
#else
  (void)entry_r12;
  if (!lcd_open(&con)) for (;;) ;
  rect(&con, 0, 0, LW, LH, 0);
  rect(&con, 0, 20, LW, 1, 0x07ff);
  line(0, TITLE, 0x07ff);
  line(2, "SD card   -", DIMC);
  line(4, RESETLINE, DIMC);
  line(6, "RESET     -", DIMC); line(7, "SETUP     -", DIMC);
  line(8, "CONFIG    -", DIMC); line(9, "LINK      -", DIMC);
  t_start = hb_last = ticks();
  int e = udc_start();
  if (e) {
    line_hex(5, "USB NOT STARTED, reason ", (uint32_t)e, 0xf800);
    line_hex(12, "otg1 ", OTG_SYSCON1, 0xffff); line_hex(13, "otg2 ", OTG_SYSCON2, 0xffff);
    line_hex(14, "ep0  ", EP_RXCFG(0), 0xffff);
    for (;;) ;
  }
  line(5, "USB       on, connect to the PC", GOOD);
  sdboot();
  for (;;) poll();
#endif
}
