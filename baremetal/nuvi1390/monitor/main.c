/* nuvi 1390 M5 = M4b + autoboot of an appended payload (NuttX) + warm restart without .data images in NuttX.
 *  Image (tools/nuvi1390/mkboot1390.py): m5.bin | pad | @RAM 0x80000 payload header {"NXPL", len, crc32, load} + blob | 0xA55A
 *  At power-on: if a valid payload is present, count down 2 s (USB up meanwhile); the power key (GPIO14 high),
 *  any USB command, or the warm flag (NuttX "reboot" -> stay in monitor) cancels; else copy to load, check CRC, call.
 *  Warm restart: NuttX writes WARM_MAGIC to 0x03dff000/4 and jumps to 0x60000 (header word 4 = "M5WR"); main()
 *  restores the pristine .data saved at cold boot (0x7a000) instead of NuttX carrying an image of it.
 *
 * Was M4b: M4 + entry snapshot @0x7c000 (shown until configured), 'L' streaming load, 'R' WDT reboot.
 * Was M4: USB RAM monitor (port of the 52's usbdebug v9 protocol), device 1209:0002.
 *
 * Boot it via the loader countdown (corner-hold, release, ~22 s): only then is the USB data path
 * routed to the SoC (docs/nuvi1390.md). Connect = M3b's variants, cycled until a bus reset arrives.
 * Interface 0: EP1 OUT (commands) / EP1 IN 0x81 (replies, heartbeat, program output), 64 B packets.
 *
 * cmd  [u8 type][u8 arg][u16 seq][u32 addr][u32 len] (+ data for 'W')
 *  'V' version            -> 'v' 0 seq ASCII
 *  'P' peek32 @addr       -> 'p' st seq addr value
 *  'D' dump len @addr, arg = width 1/2/4 -> 'd' st seq addr data[<=56] ...
 *  'W' write len<=52 @addr (RAM window only) -> 'w' st seq addr
 *  'C' crc32 len @addr (RAM window only)     -> 'c' st seq addr crc
 *  'X' call addr(api) (RAM window only)      -> 'x' 0 seq addr "started", later 'x' 0x80 seq ret
 *  'L' stream load len bytes @addr (RAM window): -> 'l' 0 seq addr "ready", host sends raw 64 B packets,
 *      -> 'l' 0x80 seq got crc32 (st 7 = timeout/short)
 *  'R' reboot via SP805 watchdog 0x101e1000 -> 'r' 0; if no reset within 3 s: 'r' 9 and carry on
 *  'h' heartbeat every ~2 s: 'h' 0 n timer(count-up ticks, 3.25 MHz)
 * st: 0 ok, 1 refused (own MUSB registers), 2 bad alignment/width, 3 bad length, 5 data abort (caught),
 *     6 outside RAM window / already running.
 * RAM window 0x01000000..0x03e00000 (below Garmin's page tables 0x03e00000 and the framebuffers).
 * Writes: framebuffer, USB registers, vectors at 0, RAM window, own stacks/.data. No flash/clock/PMIC/WDT.
 */
#define CONSOLE_CUSTOM_EXC                         /* exc_handler below: boot-screen style */
#include "../../common/console.h"
#define FB g_fb
#include "bootscr.c"                               /* the nuvi 52 monitor v11 boot screen look */

#define U 0x10200000u
#define R8(o)  (*(volatile uint8_t  *)(uintptr_t)(U + (o)))
#define R16(o) (*(volatile uint16_t *)(uintptr_t)(U + (o)))
#define FADDR    R8(0x00)
#define POWER    R8(0x01)
#define INTRTX   R16(0x02)
#define INTRRX   R16(0x04)
#define INTRTXE  R16(0x06)
#define INTRRXE  R16(0x08)
#define INTRUSB  R8(0x0a)
#define INTRUSBE R8(0x0b)
#define INDEX    R8(0x0e)
#define TXMAXP   R16(0x10)
#define CSR0     R16(0x12)
#define TXCSR    R16(0x12)
#define RXMAXP   R16(0x14)
#define RXCSR    R16(0x16)
#define COUNT0   R16(0x18)
#define RXCOUNT  R16(0x18)
#define CFGDATA  R8(0x1f)      /* INDEX 0: CONFIGDATA; INDEX n: FIFOSIZE (rx<<4 | tx, log2) */
#define FIFO(n)  R8(0x20 + 4 * (n))
#define DEVCTL   R8(0x60)
#define TXFIFOSZ  R8(0x62)
#define RXFIFOSZ  R8(0x63)
#define TXFIFOADD R16(0x64)
#define RXFIFOADD R16(0x66)
#define GLUE     (*(volatile uint16_t *)(uintptr_t)0x10200204u)

#define CSR0_RXPKTRDY    0x01
#define CSR0_TXPKTRDY    0x02
#define CSR0_SENTSTALL   0x04
#define CSR0_DATAEND     0x08
#define CSR0_SETUPEND    0x10
#define CSR0_SENDSTALL   0x20
#define CSR0_SVDRXPKTRDY 0x40
#define CSR0_SVDSETUPEND 0x80
#define TXCSR_TXPKTRDY   0x0001
#define TXCSR_FLUSHFIFO  0x0008
#define TXCSR_CLRDATATOG 0x0040
#define TXCSR_MODE       0x2000
#define RXCSR_RXPKTRDY   0x0001
#define RXCSR_FLUSHFIFO  0x0010
#define RXCSR_CLRDATATOG 0x0080

#define EP_IN  1
#define EP_OUT 1

static const uint8_t dev_desc[18] = {
  18, 1, 0x10, 0x01, 0xff, 0x00, 0x00, 64,      /* USB 1.1 (full-speed core), vendor class, EP0 64 */
  0x09, 0x12, 0x02, 0x00,                       /* VID 0x1209, PID 0x0002 (pid.codes test PID) */
  0x00, 0x01, 0, 0, 0, 1
};
static uint8_t cfg_desc[32] = {
  9, 2, 32, 0, 1, 1, 0, 0x80, 50,               /* bus powered, 100 mA */
  9, 4, 0, 0, 2, 0xff, 0x00, 0x00, 0,
  7, 5, 0x80 | EP_IN, 0x02, 64, 0, 0,           /* maxp patched from FIFOSIZE at startup */
  7, 5, EP_OUT, 0x02, 64, 0, 0
};

static unsigned g_mp_in = 64, g_mp_out = 64, g_dyn = 0;
static unsigned n_reset = 0, n_setup = 0, n_cfg = 0, n_tx = 0, n_rx = 0;
static int pending_addr = -1, configured = 0;
static const uint8_t *tx_ptr = 0; static unsigned tx_left = 0;
static uint8_t last_setup[8] = {0};

/* ---------- screen: USB steps = pills on the boot screen's USB row ---------- */
static void step(unsigned i, int ok) { bs_pill((int)i, ok); }

/* unexpected exception (a probe fault on a data abort is recovered as before) */
void exc_handler(uint32_t type, uint32_t *f, uint32_t spsr)
{
  if (type == 4 && g_probe) { g_fault = 1; f[0] = 0xbadbad00; return; }
  if (!g_fb) for (;;) ;
  bs_fatal(type, f[13], spsr, MRC(0, c6, c0, 0));
  for (;;) ;
}

/* ---------- endpoints ---------- */
static unsigned fifo_mp(unsigned log2sz) { return log2sz >= 6 ? 64 : (log2sz >= 3 ? 1u << log2sz : 0); }

static void probe_fifos(void)
{
  INDEX = 0; uint8_t cd = CFGDATA;
  g_dyn = (cd >> 2) & 1;
  INDEX = EP_IN;  uint8_t fin = CFGDATA;
  INDEX = EP_OUT; uint8_t fout = CFGDATA;
  INDEX = 0;
  if (!g_dyn) {
    g_mp_in = fifo_mp(fin & 15);
    g_mp_out = fifo_mp(fout >> 4);
  }
  if (!g_mp_in || !g_mp_out) {                 /* size register unreadable: Garmin's own values */
    g_mp_in = 16; g_mp_out = 64;
  }
  cfg_desc[22] = (uint8_t)g_mp_in;
  cfg_desc[29] = (uint8_t)g_mp_out;
}

static void ep_setup(void)
{
  INDEX = EP_IN;
  if (g_dyn) { TXFIFOSZ = 3; TXFIFOADD = 0x10; }          /* 64 B at FIFO RAM 128 */
  TXMAXP = (uint16_t)g_mp_in;
  TXCSR = TXCSR_MODE | TXCSR_CLRDATATOG | TXCSR_FLUSHFIFO;
  TXCSR = TXCSR_MODE | TXCSR_FLUSHFIFO;            /* twice: FIFO may be double-buffered */
  INDEX = EP_OUT;
  if (g_dyn) { RXFIFOSZ = 3; RXFIFOADD = 0x18; }          /* 64 B at FIFO RAM 192 */
  RXMAXP = (uint16_t)g_mp_out;
  RXCSR = RXCSR_CLRDATATOG | RXCSR_FLUSHFIFO;
  RXCSR = RXCSR_FLUSHFIFO;
  INDEX = 0;
}

/* ---------- EP0 ---------- */
static void ep0_send_chunk(void)
{
  unsigned n = tx_left > 64 ? 64 : tx_left;
  for (unsigned i = 0; i < n; i++) FIFO(0) = tx_ptr[i];
  tx_ptr += n; tx_left -= n;
  CSR0 = CSR0_TXPKTRDY | (tx_left == 0 ? CSR0_DATAEND : 0);
}

static void ep0_service(void)
{
  INDEX = 0;
  uint16_t csr = CSR0;
  if (csr & CSR0_SENTSTALL) { CSR0 = csr & ~CSR0_SENTSTALL; return; }
  if (csr & CSR0_SETUPEND) { CSR0 = CSR0_SVDSETUPEND; tx_left = 0; }
  if (pending_addr >= 0 && !(csr & CSR0_RXPKTRDY)) {
    FADDR = (uint8_t)pending_addr; pending_addr = -1; step(3, 1);
  }
  if (!(csr & CSR0_RXPKTRDY)) {
    if (tx_left > 0 && !(csr & CSR0_TXPKTRDY)) ep0_send_chunk();
    return;
  }
  uint8_t s[8];
  unsigned cnt = COUNT0 & 0x7f;
  for (unsigned i = 0; i < 8; i++) s[i] = i < cnt ? FIFO(0) : 0;
  for (unsigned i = 0; i < 8; i++) last_setup[i] = s[i];
  n_setup++; step(2, 1);

  uint8_t rt = s[0], rq = s[1];
  uint16_t wValue = (uint16_t)(s[2] | s[3] << 8), wLength = (uint16_t)(s[6] | s[7] << 8);
  static const uint8_t zero2[2] = {0, 0};
  if (rt == 0x80 && rq == 6) {                               /* GET_DESCRIPTOR */
    const uint8_t *d = 0; unsigned len = 0;
    if ((wValue >> 8) == 1) { d = dev_desc; len = sizeof dev_desc; }
    else if ((wValue >> 8) == 2) { d = cfg_desc; len = sizeof cfg_desc; }
    if (d) {
      CSR0 = CSR0_SVDRXPKTRDY;
      tx_ptr = d; tx_left = len < wLength ? len : wLength;
      ep0_send_chunk();
      return;
    }
  } else if (rt == 0x00 && rq == 5) {                        /* SET_ADDRESS */
    pending_addr = wValue & 0x7f;
    CSR0 = CSR0_SVDRXPKTRDY | CSR0_DATAEND;
    return;
  } else if (rt == 0x00 && rq == 9) {                        /* SET_CONFIGURATION */
    configured = (wValue & 0xff) != 0;
    if (configured) { ep_setup(); n_cfg++; step(4, 1); }
    CSR0 = CSR0_SVDRXPKTRDY | CSR0_DATAEND;
    return;
  } else if ((rt & 0x80) && rq == 0) {                       /* GET_STATUS */
    CSR0 = CSR0_SVDRXPKTRDY;
    tx_ptr = zero2; tx_left = wLength < 2 ? wLength : 2;
    ep0_send_chunk();
    return;
  } else if (rt == 0x01 && rq == 11) {                       /* SET_INTERFACE alt 0 */
    CSR0 = CSR0_SVDRXPKTRDY | CSR0_DATAEND;
    return;
  }
  CSR0 = CSR0_SVDRXPKTRDY | CSR0_SENDSTALL;       /* unsupported request (last_setup has it) */
}

/* ---------- connect variants (M3 never pulled D+ up) ---------- */
#define NVARIANTS 6
/* 0 garmin seq, 200ms after init  1 as 0 + HSENAB (power 0x60)  2 as 0, glue bit0 left set
   3 power 0x40 only (glue untouched)  4 glue = 0x1dc direct  5 as 0, 1 s after init */

static void connect_variant(unsigned k)
{
  POWER = 0;                                       /* disconnect, PHY off, let the host notice */
  GLUE |= 0x200;
  delay_us(1000000);
  INTRTXE = 0; INTRRXE = 0;
  INTRUSBE = 0x45;                                 /* Garmin's mask: suspend, reset, session req */
  (void)INTRUSB; (void)INTRTX; (void)INTRRX;
  FADDR = 0;
  /* External USB enable = GPIO 29, active low (the stock software clears it before connecting;
   * board init leaves it high = off after a plain power-on).  Nomadik GPIO: +0x14 DIR set, +0x08 DAT clear. */
  REG32(0x101e4014) = 1u << 29;
  REG32(0x101e4008) = 1u << 29;
  if (k != 3 && k != 4) { GLUE = 0x208; GLUE |= 4; delay_us(k == 5 ? 1000000 : 200000); }
  switch (k) {
  case 3: GLUE &= (uint16_t)~0x200; POWER = 0x40; break;
  case 4: GLUE = 0x1dc; delay_us(200000); POWER = 0x40; break;
  default:
    GLUE &= (uint16_t)~0x200;
    POWER = k == 1 ? 0x60 : 0x40;
    if (k != 2) GLUE &= (uint16_t)~1u;
    GLUE |= 0x40; GLUE |= 0x100; GLUE |= 0x90;
  }
  step(0, 1);
}


/* ---------- entry snapshot ----------
 * 0x7c000 "SNAP" (this boot), 0x7d000 = the previous boot's snapshot if RAM survived.
 * Layout: magic, nwords, then raw words of each range below, in order. */
#define SNAP ((volatile uint32_t *)0x0007c000u)
#define PREV ((volatile uint32_t *)0x0007d000u)
static const uint32_t snap_rng[][2] = {
  {0x101e0000, 0x60}, {0x101e4000, 0x60}, {0x101e5000, 0x60}, {0x101e6000, 0x60}, {0x101e7000, 0x60},
  {0x101f1000, 0x40}, {0x101f2000, 0x40}, {0x101f3000, 0x40}, {0x10200000, 0x04}, {0x10200060, 0x20}, {0x10200200, 0x10},
};
static void take_snapshot(void)
{
  if (SNAP[0] == 0x50414e53 && SNAP[1] < 0x400)
    for (unsigned i = 0; i < SNAP[1] + 2; i++) PREV[i] = SNAP[i];
  else PREV[0] = 0;
  unsigned k = 2;
  for (unsigned r = 0; r < sizeof snap_rng / sizeof snap_rng[0]; r++)
    for (unsigned o = 0; o < snap_rng[r][1]; o += 4) SNAP[k++] = REG32(snap_rng[r][0] + o);
  SNAP[1] = k - 2; SNAP[0] = 0x50414e53;           /* "SNAP" */
}


/* ---------- monitor ---------- */
#define RAMWIN_LO 0x01000000u
#define RAMWIN_HI 0x03e00000u
static int in_ramwin(uint32_t a, uint32_t len)
{ return a >= RAMWIN_LO && len <= RAMWIN_HI - RAMWIN_LO && a + len <= RAMWIN_HI; }
static int refused(uint32_t a, uint32_t len) { return a < 0x10200100u && a + len > 0x10200000u; }

__attribute__((naked)) static uint32_t probe_read8(uint32_t a)  { (void)a; __asm__ volatile ("ldrb r0, [r0]\n bx lr"); }
__attribute__((naked)) static uint32_t probe_read16(uint32_t a) { (void)a; __asm__ volatile ("ldrh r0, [r0]\n bx lr"); }

static int rd_abort = 0;
static uint32_t rd(uint32_t a, unsigned w)
{
  g_fault = 0; g_probe = 1;
  uint32_t v = w == 1 ? probe_read8(a) : w == 2 ? probe_read16(a) : probe_read(a);
  g_probe = 0; rd_abort = (int)g_fault;
  return v;
}
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t crc32_buf(const volatile uint8_t *p, uint32_t n)
{
  uint32_t c = 0xffffffffu;
  while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1))); }
  return ~c;
}

static void main_poll(void);
/* send on EP1 IN, servicing EP0 while the previous packet drains; gives up after ~0.5 s */
static int ep1_send(const uint8_t *buf, unsigned n)
{
  uint32_t t0 = ticks();
  for (;;) {
    INDEX = EP_IN;
    if (!(TXCSR & TXCSR_TXPKTRDY)) break;
    INDEX = 0;
    if (INTRUSB & 0x04) {                           /* bus reset while waiting: drop the packet */
      FADDR = 0; pending_addr = -1; configured = 0; tx_left = 0; n_reset++; return 0;
    }
    if (INTRTX & 1) ep0_service();                  /* keep control transfers alive */
    else if (CSR0 & (CSR0_RXPKTRDY | CSR0_SETUPEND | CSR0_SENTSTALL)) ep0_service();
    if (!configured || (uint32_t)(t0 - ticks()) > TIMER_HZ / 2) return 0;
  }
  if (n > g_mp_in) n = g_mp_in;                   /* never babble: a packet > maxp wedges EP1 for good */
  for (unsigned i = 0; i < n; i++) FIFO(EP_IN) = buf[i];
  TXCSR = TXCSR_MODE | TXCSR_TXPKTRDY;
  INDEX = 0;
  n_tx++;
  return 1;
}

static uint32_t up_ticks(void) { static uint32_t start = 0; static int init = 0; uint32_t now = ticks();
  if (!init) { start = now; init = 1; } return start - now; }
static void api_print(const char *s, int n)
{
  uint8_t b[64]; b[0] = 'o'; b[1] = 0; b[2] = 0; b[3] = 0;
  while (n > 0) { int k = n > 60 ? 60 : n; for (int i = 0; i < k; i++) b[4 + i] = (uint8_t)s[i]; ep1_send(b, 4 + (unsigned)k); s += k; n -= k; }
}
static uint32_t api_timer(void) { return up_ticks(); }
struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void); uint32_t (*timer)(void); void (*poll)(void); };
static const struct api g_api = { 1, api_print, api_timer, api_timer, main_poll };
static volatile int in_prog = 0;
static uint32_t n_cmd = 0;

static void handle_cmd(const uint8_t *c, unsigned n)
{
  uint8_t r[64]; uint8_t type = c[0], arg = c[1]; uint16_t seq = (uint16_t)(c[2] | c[3] << 8);
  uint32_t addr = n >= 8 ? get32(c + 4) : 0, len = n >= 12 ? get32(c + 8) : 0;
  r[2] = (uint8_t)seq; r[3] = (uint8_t)(seq >> 8);
  n_cmd++;
  if (n_cmd == 1) step(5, 1);                     /* LINK: first host command */
  bs_dot((n_cmd & 1) ? BS_HOST : BS_LINE);
  if (type == 'V') {
    static const char v[] = "nuvi1390 m5 (gpio29, stream L, reboot R, boot)";
    r[0] = 'v'; r[1] = 0;
    unsigned k = 0; while (v[k]) { r[4 + k] = (uint8_t)v[k]; k++; }
    ep1_send(r, 4 + k);
  } else if (type == 'P') {
    r[0] = 'p'; put32(r + 4, addr);
    if (addr & 3) { r[1] = 2; put32(r + 8, 0); }
    else if (refused(addr, 4)) { r[1] = 1; put32(r + 8, 0); }
    else { uint32_t v = rd(addr, 4); r[1] = rd_abort ? 5 : 0; put32(r + 8, v); }
    ep1_send(r, 12);
  } else if (type == 'D') {
    unsigned w = arg ? arg : 4;
    r[0] = 'd';
    if (!(w == 1 || w == 2 || w == 4) || (addr & (w - 1)) || (len & (w - 1))) { r[1] = 2; put32(r + 4, addr); ep1_send(r, 8); return; }
    if (len == 0 || len > 65536) { r[1] = 3; put32(r + 4, addr); ep1_send(r, 8); return; }
    if (refused(addr, len)) { r[1] = 1; put32(r + 4, addr); ep1_send(r, 8); return; }
    r[1] = 0;
    while (len) {
      unsigned k = len > 56 ? 56 : len;
      put32(r + 4, addr);
      for (unsigned i = 0; i < k; i += w) {
        uint32_t v = rd(addr + i, w);
        if (rd_abort) { r[1] = 5; put32(r + 4, addr + i); ep1_send(r, 8); return; }
        for (unsigned b = 0; b < w; b++) r[8 + i + b] = (uint8_t)(v >> (8 * b));
      }
      if (!ep1_send(r, 8 + k)) return;
      addr += k; len -= k;
    }
  } else if (type == 'W') {
    r[0] = 'w'; put32(r + 4, addr);
    int k = (int)n - 12;
    if (k < 0 || (uint32_t)k != len || len > 52) r[1] = 3;
    else if (!in_ramwin(addr, len)) r[1] = 6;
    else { volatile uint8_t *d = (volatile uint8_t *)(uintptr_t)addr; for (int i = 0; i < k; i++) d[i] = c[12 + i]; r[1] = 0; }
    ep1_send(r, 8);
  } else if (type == 'C') {
    r[0] = 'c'; put32(r + 4, addr);
    if (!in_ramwin(addr, len)) { r[1] = 6; put32(r + 8, 0); }
    else { r[1] = 0; put32(r + 8, crc32_buf((const volatile uint8_t *)(uintptr_t)addr, len)); }
    ep1_send(r, 12);
  } else if (type == 'X') {
    r[0] = 'x'; put32(r + 4, addr);
    if (!in_ramwin(addr, 4) || in_prog) { r[1] = 6; ep1_send(r, 8); return; }
    r[1] = 0; ep1_send(r, 8);
    cache_sync();                                   /* drain WB, invalidate I-cache: fresh code */
    bs_status_hex("RUNNING   program at ", addr, BS_HOST);
    in_prog = 1;
    uint32_t (*f)(const struct api *) = (uint32_t (*)(const struct api *))(uintptr_t)addr;
    uint32_t ret = f(&g_api);
    in_prog = 0;
    bs_status_hex("MONITOR   program returned ", ret, BS_OK);
    r[1] = 0x80; put32(r + 4, ret); ep1_send(r, 8);
  } else if (type == 'L') {
    r[0] = 'l'; put32(r + 4, addr);
    if (len == 0 || !in_ramwin(addr, len)) { r[1] = 6; ep1_send(r, 8); return; }
    r[1] = 0; ep1_send(r, 8);                       /* ready */
    volatile uint8_t *d = (volatile uint8_t *)(uintptr_t)addr;
    uint32_t got = 0, t0 = ticks();
    while (got < len) {
      INDEX = EP_OUT;
      if (RXCSR & RXCSR_RXPKTRDY) {
        unsigned k = RXCOUNT & 0x7f;
        if (k == 64 && !((addr + got) & 3) && len - got >= 64) {
          volatile uint32_t *dw = (volatile uint32_t *)(uintptr_t)(addr + got);
          volatile uint32_t *fw = (volatile uint32_t *)(uintptr_t)(U + 0x20 + 4 * EP_OUT);
          for (unsigned i = 0; i < 16; i++) dw[i] = *fw;
          got += 64;
        } else {
          for (unsigned i = 0; i < k; i++) { uint8_t b = FIFO(EP_OUT); if (got < len) d[got++] = b; }
        }
        RXCSR = 0;
        t0 = ticks();
      } else {
        INDEX = 0;
        if (INTRUSB & 0x04) { FADDR = 0; pending_addr = -1; configured = 0; tx_left = 0; n_reset++; return; }
        if (CSR0 & (CSR0_RXPKTRDY | CSR0_SETUPEND | CSR0_SENTSTALL)) ep0_service();
        if ((uint32_t)(t0 - ticks()) > 2u * TIMER_HZ) break;
      }
    }
    INDEX = 0;
    n_rx += got;
    r[0] = 'l'; r[1] = got == len ? 0x80 : 7; put32(r + 4, got);
    put32(r + 8, crc32_buf((const volatile uint8_t *)(uintptr_t)addr, got));
    ep1_send(r, 12);
  } else if (type == 'R') {
    r[0] = 'r'; r[1] = 0; ep1_send(r, 4);
    delay_us(50000);
    bs_status_line("REBOOT    SP805 watchdog armed", BS_AMBER);
    REG32(0x101e1c00) = 0x1acce551;                 /* unlock */
    REG32(0x101e1000) = 0x4000;                     /* load: 0.5 s at 32 kHz (RTC clockwatch on) -> reset ~1 s */
    REG32(0x101e1008) = 3;                          /* INTEN | RESEN: reset on 2nd timeout */
    REG32(0x101e1c00) = 0;
    uint32_t t0 = ticks();
    while ((uint32_t)(t0 - ticks()) < 3u * TIMER_HZ) ;
    REG32(0x101e1c00) = 0x1acce551; REG32(0x101e1008) = 0; REG32(0x101e100c) = 1; REG32(0x101e1c00) = 0;
    bs_status_line("REBOOT    no reset after 3 s - watchdog off again", BS_ERR);
    r[1] = 9; put32(r + 4, REG32(0x101e1004)); ep1_send(r, 8);
  } else {
    r[0] = '?'; r[1] = 0xff; ep1_send(r, 4);
  }
}

static unsigned variant = 0;
static uint32_t vstart = 0, hb_last = 0;
static uint16_t hb_n = 0;

/* One pass of the monitor loop; also exported to RAM programs as api->poll(). */
static void main_poll(void)
{
  uint8_t usb = INTRUSB;
  if (usb & 0x04) {
    FADDR = 0; pending_addr = -1; configured = 0; tx_left = 0;
    n_reset++; step(1, 1);
  }
  if (!n_reset && (uint32_t)(vstart - ticks()) > 8u * TIMER_HZ) {
    variant = (variant + 1) % NVARIANTS;
    connect_variant(variant);
    vstart = ticks();
  }
  uint16_t tx = INTRTX;
  if (tx & 1) ep0_service();
  else { INDEX = 0; if (CSR0 & (CSR0_RXPKTRDY | CSR0_SETUPEND | CSR0_SENTSTALL)) ep0_service(); }
  if (!configured) return;
  INDEX = EP_OUT;
  if (RXCSR & RXCSR_RXPKTRDY) {
    uint8_t c[64]; unsigned n = RXCOUNT & 0x7f;
    if (n > 64) n = 64;
    for (unsigned i = 0; i < n; i++) c[i] = FIFO(EP_OUT);
    RXCSR = 0;
    INDEX = 0;
    n_rx += n;
    /* 0xf5 = network packet still in flight from an ESP32 host: not a command, must not stop autoboot */
    if (n >= 4 && c[0] != 0xf5) handle_cmd(c, n);
  }
  INDEX = 0;
  if ((uint32_t)(hb_last - ticks()) > 2u * TIMER_HZ) {
    uint8_t h[8]; hb_last = ticks();
    h[0] = 'h'; h[1] = 0; h[2] = (uint8_t)hb_n; h[3] = (uint8_t)(hb_n >> 8); put32(h + 4, up_ticks());
    if (ep1_send(h, 8)) hb_n++;
  }
}

#define WARM_FLAG   ((volatile uint32_t *)0x03dff000u)
#define WARM_MAGIC0 0x4d524157u                     /* "WARM" */
#define WARM_MAGIC1 0x3530354du                     /* "M505" */
#define DATA_SAVE   ((volatile uint32_t *)0x0007a000u)
#ifndef PAYLOAD_ADDR
#define PAYLOAD_ADDR 0x00080000u
#endif
#define PAYLOAD     ((volatile uint32_t *)PAYLOAD_ADDR)
#define PL_MAGIC    0x4c50584eu                     /* "NXPL" */
#define KEY_DOWN()  ((*(volatile uint32_t *)0x101e4000u >> 14) & 1u)
extern uint32_t __data_start[], __data_end[];
static int warm = 0;

static void data_save_restore(void)
{
  uint32_t n = (uint32_t)(__data_end - __data_start);
  if (WARM_FLAG[0] == WARM_MAGIC0 && WARM_FLAG[1] == WARM_MAGIC1) {
    WARM_FLAG[0] = 0; WARM_FLAG[1] = 0;
    for (uint32_t i = 0; i < n; i++) __data_start[i] = DATA_SAVE[i];
    warm = 1;
  } else {
    for (uint32_t i = 0; i < n; i++) DATA_SAVE[i] = __data_start[i];
  }
}

/* returns 1 if the payload was started (never returns in practice), 0 if we stay in the monitor */
static int autoboot(void)
{
  volatile uint32_t *h = PAYLOAD;
  uint32_t len = h[1], crc = h[2], load = h[3];
  if (h[0] != PL_MAGIC || len == 0 || load != 0x01000000u || len > 0x02000000u) {
    bs_monitor("MONITOR   no NuttX payload in this image", BS_DIM); return 0;
  }
  if (warm) { bs_monitor("MONITOR   requested by NuttX (reboot)", BS_HOST); return 0; }
  bs_footer(BS_FOOTER_WAIT);
  uint32_t t0 = ticks(), cmd0 = n_cmd, last = ~0u;
  for (;;) {
    main_poll();
    uint32_t el = (uint32_t)(t0 - ticks());
    if (KEY_DOWN()) { bs_monitor("MONITOR   power key - autoboot cancelled", BS_ERR); return 0; }
    if (n_cmd != cmd0) { bs_monitor("MONITOR   host connected - autoboot cancelled", BS_HOST); return 0; }
    if (el >= 2u * TIMER_HZ) break;
    uint32_t left = (uint32_t)((uint64_t)(2u * TIMER_HZ - el) * 1000u / TIMER_HZ) + 99;
    if (left / 100 != last) {                       /* redraw every 0.1 s only: keep USB serviced */
      last = left / 100; bs_countdown(left); bs_bar(el, 2u * TIMER_HZ, BS_AMBER);
    }
  }
  bs_status_line("STARTING NuttX ...", BS_OK);
  bs_bar(1, 1, BS_OK);
  volatile uint32_t *src = h + 4, *dst = (volatile uint32_t *)(uintptr_t)load;
  for (uint32_t i = 0; i < (len + 3) / 4; i++) dst[i] = src[i];
  if (crc32_buf((const volatile uint8_t *)(uintptr_t)load, len) != crc) {
    bs_monitor("MONITOR   payload CRC mismatch - not started", BS_ERR); return 0;
  }
  cache_sync();
  in_prog = 1;
  uint32_t (*f)(const struct api *) = (uint32_t (*)(const struct api *))(uintptr_t)load;
  uint32_t ret = f(&g_api);
  in_prog = 0;
  bs_status_hex("MONITOR   NuttX returned ", ret, BS_HOST);
  bs_footer(BS_FOOTER_MON);
  return 1;
}

void main(void)
{
  data_save_restore();
  take_snapshot();                                  /* entry registers at 0x7c000 (nuvimon dump) */
  bringup_fb();
  bs_frame();
  for (int i = 0; i < 6; i++) bs_pill(i, 0);
  int m = bringup_mmu_off();
  int v = install_vectors();
  {
    volatile uint32_t *h = PAYLOAD;
    int pl = h[0] == PL_MAGIC && h[1] != 0 && h[3] == 0x01000000u && h[1] <= 0x02000000u;
    struct bs_info in = { m, v, REG32(0x00060004u) - 0x00060000u + 2, pl ? h[1] : 0, pl ? h[3] : 0, warm };
    bs_info_rows(&in);
  }
  probe_fifos();
  (void)up_ticks();
  connect_variant(variant);
  vstart = hb_last = ticks();
  if (!autoboot()) bs_footer(BS_FOOTER_MON);
  for (;;) main_poll();
}
