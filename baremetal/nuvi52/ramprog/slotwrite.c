/* Slot writer for the 52 (region 0x0e, sectors SLOT_FIRST..): stub at 0x10800000 + slot image at 0x10802000, put
 * together by tools/nuvi52/mkslot52.py slotwrite.
 *
 * The normal build CANNOT write: it only compares the slot with the image and reports.  The write code exists only
 * with -DEMMC_SLOT_WRITE (make slotwrite_armed.bin), and even then only runs when the word at 0x10801ffc is the arm
 * word (--arm).  Writing needs the owner's explicit go-ahead.  Every write is bounded to exactly the sectors of this
 * image inside [SLOT_FIRST, SLOT_END). */
#include "api.h"
#define TIMER R32(0x8002a068)
#include "../../common/dualboot.h"
#include "../monitor/slot52.h"
#include "../monitor/emmc52.h"

static const struct api *A;
static void pr(const char *s) { puts_(A, s); }
static void kv(const char *k, uint32_t v) { char b[10]; pr(k); pr("="); A->print(b, fmt_u32(b, v)); pr("  "); }

#define H ((volatile uint32_t *)STAGE_HDR)
#define SCRATCH(n) ((uint32_t *)(0x11600000u + 512u * (n)))
static uint32_t nsect;                             /* header + image sectors, set from the checked header */

static void slot_sector(uint32_t k, uint32_t bytes, uint32_t *d)   /* the tail of the last one is 0xff */
{
  uint32_t off = k * 512, end = DB_HDR_SIZE + bytes;
  for (uint32_t i = 0; i < 128; i++) d[i] = off + i * 4 < end ? H[k * 128 + i] : 0xffffffffu;
}

static int same(uint32_t k, uint32_t bytes)        /* 1 same, 0 different, -1 read error */
{
  uint32_t *got = SCRATCH(0), *want = SCRATCH(1);
  if (emmc_read(SLOT_FIRST + k, got, 1) < 0) return -1;
  slot_sector(k, bytes, want);
  for (int i = 0; i < 128; i++) if (got[i] != want[i]) return 0;
  return 1;
}

#ifdef EMMC_SLOT_WRITE
#define ARM_WORD 0x544f4c53u                       /* "SLOT" */
static int put(uint32_t k, uint32_t bytes)
{
  uint32_t *d = SCRATCH(2);
  if (k >= nsect) return -1;
  for (int i = 0; i < 2; i++) {
    slot_sector(k, bytes, d);
    int w = emmc_write1(SLOT_FIRST + k, d), e = same(k, bytes);
    if (e < 0) return -1;                          /* cannot read back: stop, no more writes */
    if (w == 0 && e == 1) return 0;
  }
  return -1;
}
#endif

__attribute__((section(".text.entry"))) uint32_t prog_main(const struct api *a)
{
  struct db_slot s;
  uint32_t diff = 0, c = 0xffffffffu, *buf = SCRATCH(0);
  A = a;
  if (db_check_header(H, &db_dev52, &s)) { pr("bad slot header\n"); return 0x51000001u; }
  for (uint32_t pos = 0; pos < s.len; pos += 32768, a->poll())
    c = db_crc_words(c, H + 128 + pos / 4, (s.len - pos > 32768 ? 32768 : s.len - pos) / 4);
  if (~c != s.crc || db_check_image_52(H + 128, &db_dev52, &s)) { pr("bad image in RAM\n"); return 0x51000002u; }
  nsect = 1 + (s.len + 511) / 512;
  if (nsect > SLOT_END - SLOT_FIRST) return 0x51000002u;
  if (emmc_init() < 0 || emmc_read(REGION_FIRST, buf, 1) < 0) { pr("storage error\n"); return 0x51000003u; }
  /* our own image (header at the start of region 0x0e, HWID pointer and length as we build them) ends before the slot */
  if (buf[0] != 0xe59ff00cu || buf[4] < 0x1000 || buf[4] + 4 > (SLOT_FIRST - REGION_FIRST) * 512) {
    pr("installed image not recognised or reaches into the slot\n"); return 0x51000004u;
  }
  kv("slot first", SLOT_FIRST); kv("last", SLOT_FIRST + nsect - 1); kv("our image", buf[4]); pr("\n");
#ifdef EMMC_SLOT_WRITE
  if (R32(STAGE_HDR - 4) == ARM_WORD) {
    uint32_t *none = SCRATCH(3);                   /* header first made invalid, written last */
    for (int i = 0; i < 128; i++) none[i] = 0;
    int e0 = same(0, s.len);
    if (e0 < 0) { pr("read error, nothing written\n"); return 0x51000003u; }
    if (e0 == 0 && emmc_write1(SLOT_FIRST, none) < 0) { pr("write failed\n"); return 0x51000005u; }
    for (uint32_t k = 1; k <= nsect; k++) {
      uint32_t j = k % nsect;                      /* 1..n-1, then 0 */
      int e = same(j, s.len);
      if (e < 0) { kv("read error, stopped at", SLOT_FIRST + j); pr("\n"); return 0x51000003u; }
      if (e != 1 && put(j, s.len) < 0) { kv("write failed at", SLOT_FIRST + j); pr("\n"); return 0x51000005u; }
      if (!(k & 15)) a->poll();
      if (!(k & 2047)) { kv("done", k); }
    }
    pr("\nwritten, comparing\n");
  }
#endif
  for (uint32_t k = 0; k < nsect; k++) {
    int e = same(k, s.len);
    if (e < 0) { kv("read error at", SLOT_FIRST + k); pr("\n"); return 0x51000003u; }
    diff += !e;
    if (!(k & 15)) a->poll();
  }
  kv("sectors", nsect); kv("different", diff); pr(diff ? "\nslot does NOT hold this image\n" : "\nslot holds this image\n");
  return diff ? 0x51000100u : 0x51000000u;
}
