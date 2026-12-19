/* btbcsp.bin - BCSP link establishment with the nuvi 1390's CSR BC5 (UART3 115200 8E1, reset GPIO53 high),
 * then read-only BCCMD GETREQs (BUILDID 0x2819, CHIPVER 0x281a, CHIPREV 0x281b) on channel 2.
 * Nothing is written to the BC5's PS store.  Prints every decoded packet.  Leaves the BC5 held in reset. */
#include <stdint.h>
#include <stddef.h>
void *memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }
struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void);
             uint32_t (*timer)(void); void (*poll)(void); };
static const struct api *A;
#define R32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define U 0x101fe000u
#define GP 0x101e5000u
#define RST (1u << 21)
#define HZ 3250000u
static void pr(const char *s) { int n = 0; while (s[n]) n++; A->print(s, n); }
static void hx(uint32_t v, int d) { char b[8]; for (int i = 0; i < d; i++) b[i] = "0123456789abcdef"[(v >> (4 * (d - 1 - i))) & 15]; A->print(b, d); }
static uint32_t ms(void) { static uint32_t t0; static int init; if (!init) { t0 = A->timer(); init = 1; } return (A->timer() - t0) / 3250; }

static void tx(uint8_t c) { while (R32(U + 0x18) & 0x20) ; R32(U) = c; }
static void txs(uint8_t c) { if (c == 0xc0) { tx(0xdb); tx(0xdc); } else if (c == 0xdb) { tx(0xdb); tx(0xdd); } else tx(c); }

static uint8_t g_txseq, g_rxack;   /* our next reliable seq; next seq we expect from the chip (sent as ack) */
static void send(int chan, int rel, const uint8_t *p, int len)
{
  uint8_t h[4];
  h[0] = (rel ? (g_txseq & 7) | 0x80 : 0) | ((g_rxack & 7) << 3);
  h[1] = chan | ((len & 15) << 4);
  h[2] = len >> 4;
  h[3] = ~(h[0] + h[1] + h[2]);
  if (rel) g_txseq++;
  tx(0xc0);
  for (int i = 0; i < 4; i++) txs(h[i]);
  for (int i = 0; i < len; i++) txs(p[i]);
  tx(0xc0);
}

static uint8_t rb[300]; static int rn; static int esc;
/* returns packet length (>=4) when a full SLIP frame is in rb, else 0 */
static int rx_poll(void)
{
  while (!(R32(U + 0x18) & 0x10)) {
    uint8_t c = R32(U) & 0xff;
    if (c == 0xc0) { int n = rn; rn = 0; esc = 0; if (n >= 4) return n; continue; }
    if (esc) { c = c == 0xdc ? 0xc0 : c == 0xdd ? 0xdb : c; esc = 0; }
    else if (c == 0xdb) { esc = 1; continue; }
    if (rn < (int)sizeof rb) rb[rn++] = c;
  }
  A->poll();
  return 0;
}

static const uint8_t SYNC[] = {0xda,0xdc,0xed,0xed}, SYNCR[] = {0xac,0xaf,0xef,0xee},
                     CONF[] = {0xad,0xef,0xac,0xed}, CONFR[] = {0xde,0xad,0xd0,0xd0};
static int eq4(const uint8_t *a, const uint8_t *b) { return a[0]==b[0] && a[1]==b[1] && a[2]==b[2] && a[3]==b[3]; }

static int g_state;      /* 0 sync, 1 conf, 2 up */
static uint16_t g_bcseq = 1;
static uint16_t g_got[3];

static void handle(int n)
{
  int rel = rb[0] >> 7, seq = rb[0] & 7, chan = rb[1] & 15, len = (rb[1] >> 4) | (rb[2] << 4);
  uint8_t *p = rb + 4;
  if (((rb[0] + rb[1] + rb[2] + rb[3]) & 0xff) != 0xff) { pr("bad hdr\n"); return; }
  if (chan == 1 && len == 4) {
    if (eq4(p, SYNC)) send(1, 0, SYNCR, 4);
    else if (eq4(p, SYNCR) && g_state == 0) { g_state = 1; pr("["); hx(ms(), 4); pr("] sync ok\n"); }
    else if (eq4(p, CONF)) send(1, 0, CONFR, 4);
    else if (eq4(p, CONFR) && g_state == 1) { g_state = 2; pr("["); hx(ms(), 4); pr("] link up\n"); }
    return;
  }
  if (rel) { if (seq == (g_rxack & 7)) g_rxack++; send(0, 0, 0, 0); }   /* ack */
  pr("["); hx(ms(), 4); pr("] ch"); hx(chan, 1); pr(rel ? " R" : " U"); pr(" len "); hx(len, 3); pr(":");
  for (int i = 0; i < len && i < 72 && 4 + i < n; i++) { pr(" "); hx(p[i], 2); }
  pr("\n");
  if (chan == 2 && len >= 10 && p[0] == 1) {           /* BCCMD GETRESP */
    uint16_t varid = p[6] | p[7] << 8, st = p[8] | p[9] << 8, v = p[10] | p[11] << 8;
    pr("  bccmd varid "); hx(varid, 4); pr(" status "); hx(st, 4); pr(" value "); hx(v, 4); pr("\n");
    if (varid >= 0x2819 && varid <= 0x281b) g_got[varid - 0x2819] = v | 0x8000u * 0;
  }
}

static void bccmd_get(uint16_t varid)
{
  uint8_t p[18] = {0};
  p[0] = 0; p[2] = 9; p[4] = g_bcseq & 0xff; p[5] = g_bcseq >> 8; g_bcseq++;
  p[6] = varid & 0xff; p[7] = varid >> 8;
  send(2, 1, p, 18);
}

__attribute__((section(".text.entry"))) uint32_t entry(const struct api *a)
{
  A = a; ms();
  R32(GP + 0x14) = RST; R32(GP + 0x04) = RST;
  R32(U + 0x30) = 0; R32(U + 0x44) = 0x7ff;
  R32(U + 0x24) = 26; R32(U + 0x28) = 3; R32(U + 0x2c) = 0x76; R32(U + 0x30) = 0x301;
  uint32_t t = ms(); while (ms() - t < 20) A->poll();
  while (!(R32(U + 0x18) & 0x10)) (void)R32(U);
  R32(GP + 0x08) = RST;                                  /* BC5 runs */
  uint32_t last = 0, asked = 0;
  int q = 0;
  while (ms() < 8000) {
    int n = rx_poll();
    if (n) handle(n);
    uint32_t now = ms();
    if (now - last >= 250 && now > 300) {
      last = now;
      if (g_state == 0) send(1, 0, SYNC, 4);
      else if (g_state == 1) send(1, 0, CONF, 4);
      else if (q < 3 && now - asked >= 500) { asked = now; bccmd_get(0x2819 + q); q++; }
      else if (q >= 3 && q < 6 && now - asked >= 500) {
        static const uint8_t hci[3][3] = { {0x01,0x10,0x00}, {0x14,0x0c,0x00}, {0x01,0x10,0x00} };
        asked = now; send(5, 1, hci[q - 3], 3); q++;          /* HCI Reset, Read_Local_Version, Read_Local_Name */
      }
    }
  }
  R32(GP + 0x04) = RST;                                  /* back into reset */
  pr("done state "); hx(g_state, 1); pr("\n");
  return g_state;
}
