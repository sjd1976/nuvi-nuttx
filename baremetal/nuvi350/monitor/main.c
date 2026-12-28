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
#define TITLE "NUVI 200  LOADER p2"
#define VERSION "nuvi200 p2 (RAM only, stream L, SD boot)"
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

#define RAMWIN_LO 0x10100000u
#define RAMWIN_HI 0x11f00000u          /* framebuffers start at 0x11fb4fc0 */
#define SD_MAXLEN (0x11e00000u - RAMWIN_LO)
#define DIMC 0x8410
#define GOOD 0x07e0
#define WARN 0xfd20

void *memset(void *d, int v, unsigned n) { volatile uint8_t *p = d; while (n--) *p++ = (uint8_t)v; return d; }

static struct con con;
static int privileged = 0, in_prog = 0;
static uint32_t n_cmd = 0, t_start = 0, hb_last = 0;
static uint16_t hb_n = 0;

static void line(unsigned row, const char *s, uint16_t fg)
{
  rect(&con, 8, row * 16, LW - 16, 16, 0);
  at(&con, row, 1); con.fg = fg; str(&con, s);
}
static void line_hex(unsigned row, const char *s, uint32_t v, uint16_t fg) { line(row, s, fg); hex(&con, v, 8); }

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
  static uint32_t last = 0;
  if (ticks() - last < TICK_HZ / 2) return;
  last = ticks();
  line_hex(12, "ALIVE ", (last - t_start) / TICK_HZ, 0xffff);
  str(&con, " s  dev "); hex(&con, DEVSTAT, 4);
  line(13, "att ", 0xffff); hex(&con, n_attach, 4);
  str(&con, " rst "); hex(&con, n_reset, 4);
  str(&con, " set "); hex(&con, n_setup, 4);
  str(&con, " cfg "); hex(&con, n_config, 4);
}

static void command(const uint8_t *c, unsigned n)
{
  uint8_t r[64] = {0};
  uint32_t addr = n >= 8 ? get32(c + 4) : 0, len = n >= 12 ? get32(c + 8) : 0;
  r[2] = c[2]; r[3] = c[3];
  put32(r + 4, addr);
  line_hex(14, "last ", n_cmd, WARN);                          /* drawn before the command runs */
  str(&con, " "); hex(&con, c[0], 2); str(&con, " "); hex(&con, addr, 8);
  if (n_cmd++ == 0) line(9, "LINK      nuvimon connected", GOOD);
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
    line_hex(10, got == len ? "LOADED    " : "LOAD CUT  ", got, got == len ? GOOD : 0xf800);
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

/* One pass of the monitor; RAM programs call it as api->poll(). */
static void poll(void)
{
  static unsigned seen_reset = 0, seen_setup = 0, seen_config = 0;
  ep0_poll();
  udc_watch();
  live();
  if (n_reset && !seen_reset)   { seen_reset = 1;  line(6, "RESET     host found the port", GOOD); }
  if (n_setup && !seen_setup)   { seen_setup = 1;  line(7, "SETUP     host is asking", GOOD); }
  if (n_config && !seen_config) { seen_config = 1; line(8, "CONFIG    ready, 1209:0004", GOOD); }
  if (!configured) return;
  uint8_t c[64];
  int n = ep1_recv(c);
  if (n >= 4) command(c, (unsigned)n);
  if (ticks() - hb_last > 2 * TICK_HZ && ep1_tx_idle()) {     /* nobody reading: skip, do not wait */
    uint8_t h[8] = {'h', 0, (uint8_t)hb_n, (uint8_t)(hb_n >> 8)};
    hb_last = ticks();
    put32(h + 4, hb_last - t_start);
    if (ep1_send(h, 8)) hb_n++;
  }
}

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
  if (e) { line(2, "SD card   ", e == 7 ? WARN : 0xf800); str(&con, why[e]); return; }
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

void main(uint32_t cpsr)
{
#ifdef NUVI200
  keep_copy();
#endif
  privileged = (cpsr & 0x1f) != 0x10;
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
}
