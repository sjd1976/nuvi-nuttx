/* Polled access to the 52's eMMC as the preboot loader leaves it (selected, sector addressed): from mt3351_emmc.c.
 * Reads only: CMD13 and CMD17.  The write code exists only with EMMC_SLOT_WRITE (ramprog/slotwrite.c) and
 * refuses every sector outside [SLOT_FIRST, SLOT_END).  Needs R32, TIMER and slot52.h. */
#ifndef EMMC52_H
#define EMMC52_H
#define E_CFG     R32(0x8002e000u)
#define E_STA     R32(0x8002e004u)                 /* bit 0 FIFO full, bit 1 FIFO empty, bit 14 clear */
#define E_INT     R32(0x8002e008u)
#define E_DAT     R32(0x8002e00cu)
#define E_SDCFG   R32(0x8002e020u)
#define E_CMD     R32(0x8002e024u)
#define E_ARG     R32(0x8002e028u)
#define E_SDSTA   R32(0x8002e02cu)
#define E_RESP    R32(0x8002e030u)
#define E_CMDSTA  R32(0x8002e040u)                 /* bit 0 done, 1 timeout, 2 CRC */
#define E_DATSTA  R32(0x8002e044u)
#define E_TMO     914062u                          /* 1 s */

static int emmc_idle(uint32_t mask)
{
  uint32_t t = TIMER;
  while (E_SDSTA & mask) if (TIMER - t > E_TMO) return -1;
  return 0;
}

static int emmc_cmd(uint32_t cmd, uint32_t arg, uint32_t *resp)
{
  uint32_t word, t, s;
  if (cmd == 13) word = 13 | 1u << 7;
  else if (cmd == 17) word = 17 | 1u << 7 | 1u << 11;
#ifdef EMMC_SLOT_WRITE
  else if (cmd == 24 && arg >= SLOT_FIRST && arg < SLOT_END) word = 24 | 1u << 7 | 1u << 11 | 1u << 13;
  else if (cmd == 12) word = 12 | 7u << 7 | 1u << 14;
#endif
  else return -1;                                  /* never anything else */
  if (emmc_idle(cmd == 13 || cmd == 12 ? 1 : 3) < 0) return -1;
  E_STA |= 0x4000;
  E_ARG = arg; E_CMD = word;
  for (t = TIMER;;) {
    s = E_CMDSTA;
    if (s & 6) return -1;
    if (s & 1) break;
    if (TIMER - t > E_TMO) return -1;
  }
  *resp = E_RESP;
  return 0;
}

static int emmc_data_done(uint32_t max)
{
  uint32_t t = TIMER, s;
  for (;;) {
    s = E_DATSTA;
    if (s & 6) return -1;
    if (s & 1) return 0;
    if (TIMER - t > max) return -1;
  }
}

static int emmc_ready(void)                        /* the card must be in 'tran' */
{
  uint32_t r;
  return emmc_cmd(13, 1u << 16, &r) < 0 || ((r >> 9) & 15) != 4 ? -1 : 0;
}

static int emmc_read1(uint32_t sector, volatile uint32_t *d)
{
  uint32_t cfg, r, t, i = 0;
  int ret;
  if (emmc_ready() < 0) return -1;
  E_SDCFG = (E_SDCFG & ~0xfffu) | 512;
  if (emmc_idle(6) < 0) return -1;
  cfg = E_CFG;
  E_CFG = (cfg & 0x0fffffffu) | 0x10000000u;       /* by CPU, no DMA */
  E_STA |= 0x4000;
  ret = emmc_cmd(17, sector, &r);
  if (ret == 0 && (r & 0x62d80000u)) ret = -1;
  for (t = TIMER; ret == 0 && i < 128;) {
    if (!(E_STA & 2)) d[i++] = E_DAT;
    else if (TIMER - t > E_TMO) ret = -1;
  }
  if (ret == 0) ret = emmc_data_done(E_TMO);
  E_CFG = cfg;
  return ret;
}

static int emmc_init(void) { return emmc_ready(); }
static int emmc_read(uint32_t sector, volatile uint32_t *d, uint32_t n)
{
  for (uint32_t i = 0; i < n; i++) {
    int tries = 3;
    while (emmc_read1(sector + i, d + i * 128) < 0) if (--tries == 0) return -1;
  }
  return 0;
}

#ifdef EMMC_SLOT_WRITE
static void emmc_reset(void)                       /* controller only */
{
  uint32_t t;
  E_CFG |= 8; t = TIMER; while (TIMER - t < 32) ;
  E_CFG &= ~8u; t = TIMER; while (TIMER - t < 32) ;
}

static int emmc_write1(uint32_t sector, const volatile uint32_t *d)
{
  uint32_t cfg, r, t, i = 0;
  int ret;
  if (sector < SLOT_FIRST || sector >= SLOT_END) return -1;
  if (emmc_ready() < 0) return -1;
  emmc_reset();                                    /* after a read, FIFO writes vanish without this */
  E_SDCFG = (E_SDCFG & ~0xfffu) | 512;
  if (emmc_idle(6) < 0) return -1;
  cfg = E_CFG;
  E_CFG = (cfg & 0x0fddffffu) | 0x10000000u;
  E_STA |= 0x4000;
  (void)E_CMDSTA; (void)E_DATSTA; (void)E_INT;
  ret = emmc_cmd(24, sector, &r);
  if (ret < 0) { E_CFG = cfg; emmc_reset(); return -1; }
  if (r & 0x62d80000u) ret = -1;
  (void)E_INT;
  for (t = TIMER; ret == 0 && i < 128;) {
    if (!(E_STA & 1)) E_DAT = d[i++];
    else if (TIMER - t > E_TMO) ret = -1;
  }
  if (ret == 0) ret = emmc_data_done(3 * E_TMO);
  E_CFG = cfg;
  if (ret < 0) {                                   /* leave the data state */
    if (E_SDSTA & 3) emmc_reset();
    if (emmc_ready() < 0) emmc_cmd(12, 0, &r);
  }
  for (t = TIMER;;) {                              /* programming */
    if (emmc_cmd(13, 1u << 16, &r) < 0 || (r & 0x00f80000u)) return -1;
    if ((r & 0x100) && ((r >> 9) & 15) == 4) return ret;
    if (TIMER - t > 2 * E_TMO) return -1;
  }
}
#endif
#endif
