/* SD card, read only (see sdboot.h) */
#define MMC(o)  R16(0xfffb7800u + (o))
#define MS(n)   (TICK_HZ * (n) / 1000 + 1)
#define C_R1 0x0100
#define C_AC 0x2000
#define C_BCR 0x1000
static int sd_hc, sd_wide;
static uint32_t sd_rca, sd_div;

static void wait_ticks(uint32_t n) { uint32_t t0 = ticks(); while (ticks() - t0 < n) ; }
static uint32_t sd_rsp(int hi) { return (uint32_t)MMC(0x40 + 4 * hi) << 16 | MMC(0x3c + 4 * hi); }
static int sd_cmd(uint32_t word, uint32_t arg)
{
  uint32_t t = ticks();
  MMC(0x10) = 0xffff; MMC(0x04) = (uint16_t)arg; MMC(0x08) = (uint16_t)(arg >> 16); MMC(0) = (uint16_t)word;
  for (;;) {
    uint16_t st = MMC(0x10);
    if (st & 0x4180) return 1;
    if (st & 1) return 0;
    if (ticks() - t > MS(200)) return 1;
  }
}
static void sd_con(void) { MMC(0x0c) = (uint16_t)((sd_wide ? 0x8000 : 0) | 0x0800 | sd_div); wait_ticks(5); }

static int sd_try(uint32_t sector, uint8_t *b, unsigned n)
{
  unsigned left = n * 256;
  int bad = 0;
  MMC(0x24) = 511; MMC(0x28) = (uint16_t)(n - 1); MMC(0x2c) = 31 << 8;
  if (sd_cmd(18 | 0x8000 | C_R1 | 0x3000, sd_hc ? sector : sector * 512)) return 1;
  if (sd_rsp(7) & 0x62d80000) bad = 1;
  uint32_t t = ticks();
  while (!bad) {
    uint16_t st = MMC(0x10);
    if (st & 0x4060) bad = 1;
    else if (left && (st & 0x0408)) {
      unsigned k = left < 32 ? left : 32;
      MMC(0x10) = 0x0400;
      left -= k;
      for (; k; k--, b += 2) { uint16_t v = MMC(0x20); b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
      t = ticks();
    }
    else if (!left && (st & 8)) break;
    else if (ticks() - t > MS(1000)) bad = 1;
  }
  sd_cmd(12 | C_R1 | C_AC, 0);
  t = ticks();
  while (sd_cmd(13 | C_R1 | C_AC, sd_rca << 16) || (sd_rsp(7) & 0x1f00) != 0x0900)
    if (ticks() - t > MS(1000)) return 1;
  return bad;
}
static int sd_read(uint32_t sector, uint8_t *b, unsigned n)
{
  for (int i = 0; i < 3; i++) if (!sd_try(sector, b, n)) return 0;
  return 1;
}

static int sd_open(void)                                           /* 0 = card ready */
{
  uint32_t t, c; int v2;
  R32(0xfffe1080u) |= 1u << 23;
  MMC(0x0c) = 0; MMC(0x14) = 0; MMC(0x18) = 0xfd; MMC(0x1c) = 0xffff; MMC(0x34) = 0x20;
  sd_wide = 0; sd_div = 240; sd_rca = 0;
  sd_con();
  MMC(0x10) = 0xffff; MMC(0) = 0x80; wait_ticks(MS(5));
  sd_cmd(0, 0); wait_ticks(MS(2));
  v2 = !sd_cmd(8 | 0x0300 | C_BCR, 0x1aa) && (sd_rsp(7) & 0xfff) == 0x1aa;
  if (!v2) { sd_cmd(0, 0); wait_ticks(MS(2)); }
  t = ticks();
  do {
    if (sd_cmd(55 | C_R1 | C_AC, 0) || sd_cmd(41 | 0x0300 | C_BCR, 0x00300000 | (v2 ? 1u << 30 : 0))) return 1;
    c = sd_rsp(7);
    if (ticks() - t > MS(1500)) return 1;
    wait_ticks(MS(10));
  } while (!(c >> 31));
  sd_hc = (c >> 30) & 1;
  if (sd_cmd(2 | 0x0200 | C_BCR, 0) || sd_cmd(3 | 0x0600 | C_BCR, 0)) return 1;
  sd_rca = sd_rsp(7) >> 16;
  if (sd_cmd(7 | 0x0900 | C_AC, sd_rca << 16)) return 1;
  t = ticks();
  while (sd_cmd(13 | C_R1 | C_AC, sd_rca << 16) || (sd_rsp(7) & 0x1f00) != 0x0900)
    if (ticks() - t > MS(1000)) return 1;
  if (!sd_hc && sd_cmd(16 | C_R1 | C_AC, 512)) return 1;
  if (!sd_cmd(55 | C_R1 | C_AC, sd_rca << 16) && !sd_cmd(6 | C_R1 | C_AC, 2)) sd_wide = 1;
  for (sd_div = 2; sd_div <= 4; sd_div += 2) {                     /* 24 MHz like the stock firmware, else 12 */
    sd_con();
    if (!sd_read(0, secbuf, 1)) return 0;
  }
  return 1;
}
