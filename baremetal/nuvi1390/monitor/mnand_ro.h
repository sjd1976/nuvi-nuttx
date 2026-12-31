/* Read-only polled access to the internal moviNAND (SDI0 = ARM PL180, ST variant) for the monitor and RAM
 * programs.  Same command sequence as nuttx sta206x_mnand.c, minus everything that writes: the only commands
 * here are 0/1/2/3/6/7/9/12/13/16/17/18 (6 = bus width, volatile).  Every wait is bounded.  Needs REG32 and ticks(). */
#ifndef MNAND_RO_H
#define MNAND_RO_H
#define SDI(o)     REG32(0x101f6000u + (o))
#define SD_PWR     SDI(0x00)
#define SD_CLK     SDI(0x04)
#define SD_ARG     SDI(0x08)
#define SD_CMD     SDI(0x0c)
#define SD_RSP0    SDI(0x14)
#define SD_DTIMER  SDI(0x24)
#define SD_DLEN    SDI(0x28)
#define SD_DCTRL   SDI(0x2c)
#define SD_STA     SDI(0x34)
#define SD_ICR     SDI(0x38)
#define SD_MASK    SDI(0x3c)
#define SD_FIFO    SDI(0x80)
#define SD_RXAVL   (1u << 21)
#define SD_DEND    (1u << 8)
#define SD_DERR    0x22au                          /* data CRC, data timeout, overrun, start bit */
#define SD_MS      3250u                           /* timer ticks */

/* The soldered chip is byte addressed (< 2 GB).  Never taken from the OCR: that reply has no CRC, and a flipped
 * bit would send every access to the wrong place. */

enum { SDR_NONE, SDR_SHORT, SDR_NOCRC, SDR_LONG };
static inline int sd_cmd(uint32_t idx, uint32_t arg, int rt, uint32_t *rsp)
{
  uint32_t s, t0, done = rt == SDR_NONE ? 0x80u : 0x45u;
  SD_ICR = 0xc5;
  SD_ARG = arg;
  SD_CMD = idx | 0x400u | (rt != SDR_NONE ? 0x40u : 0) | (rt == SDR_LONG ? 0x80u : 0);
  t0 = ticks();
  while (!((s = SD_STA) & done))
    if ((uint32_t)(t0 - ticks()) > 100u * SD_MS) { SD_CMD = 0; return -1; }
  if (rsp) *rsp = SD_RSP0;
  SD_ICR = 0xc5;
  return (s & 4) || ((s & 1) && rt != SDR_NOCRC) ? -1 : 0;
}

static inline int mnand_wait_tran(void)
{
  uint32_t r1, t0 = ticks();
  do if (sd_cmd(13, 1u << 16, SDR_SHORT, &r1) == 0 && ((r1 >> 9) & 15) == 4 && (r1 & 0x100)) return 0;
  while ((uint32_t)(t0 - ticks()) < 500u * SD_MS);
  return -1;
}

static inline int mnand_init(void)
{
  uint32_t ocr = 0, t0;
  SD_DCTRL = 0;
  SD_CLK = 0x100 | 118;                            /* 400 kHz, 1 bit */
  SD_PWR = SD_PWR | 3;
  SD_MASK = 0;
  delay_us(1000);
  sd_cmd(0, 0, SDR_NONE, 0);
  t0 = ticks();
  while (sd_cmd(1, 0x40300000u, SDR_NOCRC, &ocr) < 0 || !(ocr & 0x80000000u))
    if ((uint32_t)(t0 - ticks()) > 1000u * SD_MS) return -1;
  if (sd_cmd(2, 0, SDR_LONG, 0) < 0 || sd_cmd(3, 1u << 16, SDR_SHORT, 0) < 0 ||
      sd_cmd(9, 1u << 16, SDR_LONG, 0) < 0 || sd_cmd(7, 1u << 16, SDR_SHORT, 0) < 0 ||
      sd_cmd(16, 512, SDR_SHORT, 0) < 0 || sd_cmd(6, 0x01b70100u, SDR_SHORT, 0) < 0 || mnand_wait_tran() < 0)
    return -1;
  SD_CLK = 0x800 | 0x100 | 2;                      /* 12 MHz, 4 bit */
  return 0;
}

static inline int mnand_read1(uint32_t sector, volatile uint32_t *buf, uint32_t nblk)
{
  uint32_t words = nblk * 128, n = 0, s, t0;
  int ret;
  SD_DCTRL = 0;
  SD_ICR = 0x00c007ffu;
  SD_DTIMER = 0xffffffffu;
  SD_DLEN = nblk * 512;
  SD_DCTRL = 0x93;                                 /* 512 B blocks, card -> host, enable */
  ret = sd_cmd(nblk > 1 ? 18 : 17, sector * 512, SDR_SHORT, 0);
  if (ret == 0) {
    t0 = ticks();
    for (;;) {
      s = SD_STA;
      while ((s & SD_RXAVL) && n < words) { buf[n++] = SD_FIFO; s = SD_STA; }
      if (s & (SD_DERR | SD_DEND)) break;
      if ((uint32_t)(t0 - ticks()) > 250u * SD_MS) { s = SD_DERR; break; }
    }
    while ((SD_STA & SD_RXAVL) && n < words) buf[n++] = SD_FIFO;
    if ((s & SD_DERR) || n != words) ret = -1;
  }
  SD_DCTRL = 0;
  SD_ICR = 0x00c007ffu;
  if (nblk > 1) sd_cmd(12, 0, SDR_SHORT, 0);
  return ret;
}

/* On errors: retry, then (not in the slot writer) once more after a fresh card init */
static inline int mnand_read(uint32_t sector, volatile uint32_t *buf, uint32_t nblk)
{
#ifdef MNAND_NO_REINIT
  const int tries = 3;
#else
  const int tries = 4;
#endif
  for (int i = 0; i < tries; i++) {
    if (i == 3 && mnand_init() < 0) break;
    if (mnand_read1(sector, buf, nblk) == 0) return 0;
    mnand_wait_tran();
  }
  return -1;
}
#endif
