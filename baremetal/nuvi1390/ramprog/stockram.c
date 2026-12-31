/* Start the original firmware from RAM only: this stub (linked at 0x020ff000, 4 KB) followed by the slot
 * image at 0x02100000.  tools/nuvi1390/mkslot1390.py ramtest puts the file together.
 *   nuvimon.py run FILE --addr 0x020ff000
 * The word at 0x020ffffc decides: anything but GO = check everything, report, return (also leaves the copy in
 * RAM for the menu of a RAM-run monitor); GO = check, then start it.  Nothing is written to flash here - but
 * the firmware itself writes its settings and logs once it runs. */
#include "ramlib.h"
#include "../../common/dualboot.h"
#include "../monitor/slot1390.h"
#include "../monitor/stockboot.h"

#define MODE_WORD REG32(STAGE_HDR - 4)
#define MODE_GO   0x21214f47u                      /* "GO!!" */

__attribute__((section(".text.entry"))) uint32_t entry(const struct api *a)
{
  const volatile uint32_t *h = (const volatile uint32_t *)STAGE_HDR, *img = (const volatile uint32_t *)STAGE_IMG;
  struct db_slot s;
  uint32_t c = 0xffffffffu, bad = 0;
  A = a;
  int e = db_check_header(h, &db_dev1390, &s);
  kv("header", (uint32_t)e);
  if (e) { pr("\n"); return 0x57000000u | (uint32_t)e; }
  for (uint32_t pos = 0; pos < s.len; pos += 32768) {
    uint32_t n = s.len - pos;
    c = db_crc_words(c, img + pos / 4, (n > 32768 ? 32768 : n) / 4);
    a->poll();
  }
  if (~c != s.crc) bad |= 1;
  if (db_check_image_1390(img, &db_dev1390, &s)) bad |= 2;
  if (!stock_cpu_ok()) bad |= 4;
  if (!res_ok() || !stock_regs_ok(RES_REGS)) bad |= 8;
  kv("bytes", s.len); kv("crc", ~c); kv("problems", bad); pr("(1 crc, 2 image, 4 mmu on, 8 not a fresh power-on)\n");
  if (res_ok()) {
    kv("r12", RES_REGS[12]); kv("r11", RES_REGS[11]); kv("r10", RES_REGS[10]); kv("r9", RES_REGS[9]);
    kv("lr", RES_REGS[14]); pr("\n");
  }
  if (bad) return 0x57000100u | bad;
  if (MODE_WORD != MODE_GO) { pr("check only: all good, not started\n"); return 0x57000200u; }
  pr("starting the original firmware\n");
  for (uint32_t t0 = ticks(); (uint32_t)(t0 - ticks()) < TIMER_HZ / 4; ) a->poll();
  stock_go(&s, RES_REGS);
}
