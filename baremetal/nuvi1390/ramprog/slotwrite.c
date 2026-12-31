/* Slot writer for the 1390 (region 0x0e, sectors SLOT_FIRST..): stub at 0x020ff000 + slot image at 0x02100000,
 * put together by tools/nuvi1390/mkslot1390.py slotwrite.
 *
 * The normal build CANNOT write: it only compares the slot with the image and reports.  The write code exists
 * only with -DSLOT_WRITE_ARMED (make slotwrite_armed.bin), and even then only runs when the word at 0x020ffffc
 * is the arm word (mkslot1390.py --arm).  Writing this area needs the owner's explicit go-ahead.
 * Every write is bounded to exactly the sectors of this image inside [SLOT_FIRST, SLOT_END). */
#define MNAND_NO_REINIT                            /* never re-initialise the card between writes */
#include "ramlib.h"
#include "../../common/dualboot.h"
#include "../monitor/slot1390.h"
#include "../monitor/mnand_ro.h"

#define H ((volatile uint32_t *)STAGE_HDR)
#define SCRATCH(n) ((uint32_t *)(uintptr_t)(0x02e00000u + 512u * (n)))         /* outside the 4 KB stub */
#define buf SCRATCH(0)
static uint32_t nsect;                             /* header + image sectors, set from the checked header */

/* sector k of the slot; the tail of the last one is 0xff */
static void slot_sector(uint32_t k, uint32_t bytes, uint32_t *d)
{
  uint32_t off = k * 512, end = DB_HDR_SIZE + bytes;
  for (uint32_t i = 0; i < 128; i++) d[i] = off + i * 4 < end ? H[k * 128 + i] : 0xffffffffu;
}

static int same(uint32_t k, uint32_t bytes)        /* 1 same, 0 different, -1 read error */
{
  uint32_t *want = SCRATCH(1);
  if (mnand_read(SLOT_FIRST + k, buf, 1) < 0) return -1;
  slot_sector(k, bytes, want);
  for (int i = 0; i < 128; i++) if (buf[i] != want[i]) return 0;
  return 1;
}

#ifdef SLOT_WRITE_ARMED
#define ARM_WORD 0x544f4c53u                       /* "SLOT" */
static int write1(uint32_t k, const uint32_t *d)
{
  uint32_t n = 0, s, t0, r1 = 0, sector = SLOT_FIRST + k;
  int ret;
  if (k >= nsect || sector < SLOT_FIRST || sector >= SLOT_END) return -1;
  SD_DCTRL = 0; SD_ICR = 0x00c007ffu; SD_DTIMER = 0xffffffffu; SD_DLEN = 512;
  ret = sd_cmd(24, sector * 512, SDR_SHORT, 0);
  if (ret == 0) {
    SD_DCTRL = 0x91;                               /* 512 B, host -> card, enable */
    t0 = ticks();
    for (;;) {
      s = SD_STA;
      while (!(s & (1u << 16)) && n < 128) { SD_FIFO = d[n++]; s = SD_STA; }
      if (s & (0x21au | SD_DEND)) break;           /* data CRC, timeout, underrun, start bit */
      if ((uint32_t)(t0 - ticks()) > 500u * SD_MS) { s = 0x8; break; }
    }
    if ((s & 0x21au) || n != 128) ret = -1;
  }
  SD_DCTRL = 0; SD_ICR = 0x00c007ffu;
  if (mnand_wait_tran() < 0 || sd_cmd(13, 1u << 16, SDR_SHORT, &r1) < 0 || (r1 & 0xfdf90000u)) ret = -1;
  return ret;
}
static int put(uint32_t k, uint32_t bytes)
{
  uint32_t *d = SCRATCH(2);
  for (int i = 0; i < 2; i++) {
    slot_sector(k, bytes, d);
    int w = write1(k, d), e = same(k, bytes);
    if (e < 0) return -1;                          /* cannot read back: stop, no more writes */
    if (w == 0 && e == 1) return 0;
  }
  return -1;
}
#endif

__attribute__((section(".text.entry"))) uint32_t entry(const struct api *a)
{
  struct db_slot s;
  uint32_t diff = 0, c = 0xffffffffu;
  A = a;
  if (db_check_header(H, &db_dev1390, &s)) { pr("bad slot header\n"); return 0x51000001u; }
  for (uint32_t pos = 0; pos < s.len; pos += 32768, a->poll())
    c = db_crc_words(c, H + 128 + pos / 4, (s.len - pos > 32768 ? 32768 : s.len - pos) / 4);
  if (~c != s.crc || db_check_image_1390(H + 128, &db_dev1390, &s)) { pr("bad image in RAM\n"); return 0x51000002u; }
  nsect = 1 + (s.len + 511) / 512;
  if (mnand_init() < 0 || mnand_read(REGION_FIRST, buf, 1) < 0) { pr("storage error\n"); return 0x51000003u; }
  /* our own image must end before the slot */
  if (buf[0] != 0xea000002u || buf[1] < STOCK_LOAD || buf[1] - STOCK_LOAD + 2 > (SLOT_FIRST - REGION_FIRST) * 512) {
    pr("installed image not recognised or reaches into the slot\n"); return 0x51000004u;
  }
  kv("slot first", SLOT_FIRST); kv("last", SLOT_FIRST + nsect - 1); pr("\n");
#ifdef SLOT_WRITE_ARMED
  if (REG32(STAGE_HDR - 4) == ARM_WORD) {
    uint32_t *none = SCRATCH(3);                   /* header first made invalid, written last */
    for (int i = 0; i < 128; i++) none[i] = 0;
    int e0 = same(0, s.len);
    if (e0 < 0) { pr("read error, nothing written\n"); return 0x51000003u; }
    if (e0 == 0 && write1(0, none) < 0) { pr("write failed\n"); return 0x51000005u; }
    for (uint32_t k = 1; k <= nsect; k++) {
      uint32_t j = k % nsect;                      /* 1..n-1, then 0 */
      int e = same(j, s.len);
      if (e < 0) { kv("read error, stopped at", SLOT_FIRST + j); pr("\n"); return 0x51000003u; }
      if (e != 1 && put(j, s.len) < 0) { kv("write failed at", SLOT_FIRST + j); pr("\n"); return 0x51000005u; }
      if (!(k & 63)) a->poll();
      if (!(k & 2047)) kv("done", k);
    }
    pr("written, comparing\n");
  }
#endif
  for (uint32_t k = 0; k < nsect; k++) {
    int e = same(k, s.len);
    if (e < 0) { kv("read error at", SLOT_FIRST + k); pr("\n"); return 0x51000003u; }
    diff += !e;
    if (!(k & 63)) a->poll();
  }
  kv("sectors", nsect); kv("different", diff); pr(diff ? "\nslot does NOT hold this image\n" : "\nslot holds this image\n");
  return diff ? 0x51000100u : 0x51000000u;
}
