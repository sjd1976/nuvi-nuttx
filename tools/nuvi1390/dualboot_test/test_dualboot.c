/* PC tests of baremetal/common/dualboot.h (header, CRC, bounds, pen filter, touch mapping, menu). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../baremetal/common/dualboot.h"
#include "../../../baremetal/nuvi1390/monitor/slot1390.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); fails++; } } while (0)

static uint32_t h[128], img[1024];
static void good(void)
{
  memset(h, 0, sizeof h); memset(img, 0x5a, sizeof img);
  img[0] = 0xea000002; img[1] = 0x60000 + 4000; img[2] = 0x60000 + 0x40; img[3] = 0x60000 + 0x42;
  ((uint16_t *)img)[2000] = 0xa55a; ((uint16_t *)img)[0x20] = 972;
  h[0] = DB_MAGIC; h[1] = 1; h[2] = 972; h[3] = 0x60000; h[4] = 4096; h[6] = 4000;
  h[5] = ~db_crc_words(~0u, img, 1024);
}
static int hdr(void) { struct db_slot s; h[127] = ~db_crc_words(~0u, h, 127); return db_check_header(h, &db_dev1390, &s); }

static void t_header(void)
{
  struct db_slot s;
  static const uint32_t w[] = { 0x34333231, 0x38373635 };                     /* "12345678" */
  CHECK(~db_crc_words(~0u, w, 2) == 0x9ae0daafu);
  good(); CHECK(hdr() == DB_OK); CHECK(db_check_header(h, &db_dev1390, &s) == DB_OK && s.len == 4096 && s.copy_len == 4000);
  h[20] ^= 1; CHECK(db_check_header(h, &db_dev1390, &s) == DB_BAD_HDR);
  good(); h[0] = 0xffffffff; CHECK(hdr() == DB_NO_MAGIC);
  good(); h[1] = 2; CHECK(hdr() == DB_BAD_HDR);
  good(); h[7] = 1; CHECK(hdr() == DB_BAD_HDR);
  good(); h[2] = 1613; CHECK(hdr() == DB_BAD_DEVICE);
  good(); h[3] = 0x10032000; CHECK(hdr() == DB_BAD_DEVICE);
  good(); h[4] = SLOT_IMG_MAX; CHECK(hdr() == DB_OK);
  good(); h[4] = SLOT_IMG_MAX + 4; CHECK(hdr() == DB_BAD_SIZE);
  good(); h[4] = 0xfffffffc; CHECK(hdr() == DB_BAD_SIZE);
  good(); h[4] = 0; CHECK(hdr() == DB_BAD_SIZE);
  good(); h[4] = 4097; CHECK(hdr() == DB_BAD_SIZE);
  good(); h[6] = 4095; CHECK(hdr() == DB_BAD_SIZE);
  good(); h[6] = 0; CHECK(hdr() == DB_BAD_SIZE);
  CHECK(SLOT_FIRST + 1 + (SLOT_IMG_MAX + 511) / 512 <= SLOT_END);
}
static int im(void) { struct db_slot s = { 4096, 0, 4000 }; return db_check_image_1390(img, &db_dev1390, &s); }
static void t_image(void)
{
  good(); CHECK(im() == DB_OK);
  good(); img[0] = 0; CHECK(im());
  good(); img[1] += 2; CHECK(im());
  good(); ((uint16_t *)img)[2000] = 0; CHECK(im());
  good(); img[2] = 0x60000 + 4000; CHECK(im());
  good(); img[2] = 0x100; CHECK(im());
  good(); img[2] = 0xfffffffe; CHECK(im());
  good(); ((uint16_t *)img)[0x20] = 1613; CHECK(im());
}

static void t_touch(void)
{
  int x, y;
  /* readings of the real panel (calibrated in NuttX): button centres and corners */
  static const int t[][4] = { { 337, 528, 124, 125 }, { 689, 533, 356, 125 }, { 335, 373, 124, 207 }, { 688, 378, 356, 207 },
                              { 687, 346, 356, 224 }, { 151, 762, 0, 0 }, { 873, 259, 479, 271 } };
  for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
    db_touch_map(t[i][0], t[i][1], &x, &y); CHECK(abs(x - t[i][2]) <= 2 && abs(y - t[i][3]) <= 2);
  }
  db_touch_map(337, 528, &x, &y); CHECK(db_hit(x, y) == DB_OS);  db_touch_map(689, 533, &x, &y); CHECK(db_hit(x, y) == DB_STOCK);
  db_touch_map(335, 373, &x, &y); CHECK(db_hit(x, y) == DB_MON); db_touch_map(688, 378, &x, &y); CHECK(db_hit(x, y) == DB_LOADER);
  db_touch_map(0, 1023, &x, &y); CHECK(x == 0 && y == 0);
  db_touch_map(1023, 0, &x, &y); CHECK(x == 479 && y == 271);
  db_touch_map(-5, 100000, &x, &y); CHECK(x == 0 && y == 0);
  CHECK(db_hit(120, 120) == DB_OS); CHECK(db_hit(350, 120) == DB_STOCK); CHECK(db_hit(120, 200) == DB_MON); CHECK(db_hit(350, 200) == DB_LOADER); CHECK(db_hit(240, 200) == -1);
  CHECK(db_hit(240, 120) == -1); CHECK(db_hit(0, 0) == -1); CHECK(db_hit(479, 271) == -1);
}
static void t_pen(void)
{
  struct db_pen p; int i;
  memset(&p, 0, sizeof p);
  for (i = 0; i < 1000; i++) CHECK(db_pen_step(&p, 1, 1, 100, 100) == PEN_NONE);        /* stuck from the start */
  for (i = 0; i < 2; i++) db_pen_step(&p, 0, 0, 0, 0);
  CHECK(db_pen_step(&p, 1, 1, 1, 1) == PEN_NONE && !p.armed);
  for (i = 0; i < 3; i++) CHECK(db_pen_step(&p, 0, 0, 0, 0) == PEN_NONE);
  CHECK(db_pen_step(&p, 1, 0, 0, 0) == PEN_NONE); CHECK(db_pen_step(&p, 1, 0, 0, 0) == PEN_NONE);  /* no position */
  CHECK(db_pen_step(&p, 1, 1, 10, 20) == PEN_NONE); CHECK(db_pen_step(&p, 1, 1, 11, 21) == PEN_DOWN);
  CHECK(db_pen_step(&p, 1, 1, 30, 40) == PEN_NONE);
  CHECK(db_pen_step(&p, 0, 0, 0, 0) == PEN_NONE); CHECK(db_pen_step(&p, 1, 1, 31, 41) == PEN_NONE); /* dip */
  CHECK(db_pen_step(&p, 0, 0, 0, 0) == PEN_NONE); CHECK(db_pen_step(&p, 0, 0, 0, 0) == PEN_NONE);
  CHECK(db_pen_step(&p, 0, 0, 0, 0) == PEN_TAP); CHECK(p.x0 == 11 && p.x == 31 && p.y == 41);
}

/* ---- menu, driven in 10 ms steps ---- */
static struct db_menu m; static struct db_in in; 
static int run(uint32_t ms) { int a = 0; for (uint32_t e = in.ms + ms; in.ms < e && !a; ) { in.ms += 10; a = db_menu_step(&m, &in); in.pen = 0; } return a; }
static void start(int os, int mon) { memset(&in, 0, sizeof in); in.stock = STOCK_NONE; db_menu_init(&m, 0, os, mon, 0); }
static int tap(int x, int y)
{
  int a; in.x0 = in.x = x; in.y0 = in.y = y;
  in.pen = PEN_DOWN; if ((a = run(10))) return a;
  if ((a = run(100))) return a;
  in.pen = PEN_TAP; return run(10);
}
static int key(uint32_t ms) { int a; in.key = 1; a = run(ms); in.key = 0; return a ? a : run(50); }

static void t_menu(void)
{
  start(1, 0); CHECK(run(DB_COUNTDOWN_MS - 10) == ACT_NONE); CHECK(run(20) == ACT_OS);                  /* nothing touched */
  start(1, 0); run(500); in.host = 1; CHECK(run(10) == ACT_MON_HOST);
  start(1, 0); run(500); CHECK(tap(120, 120) == ACT_NONE && m.state == ST_MENU);        /* opening tap picks nothing */
  CHECK(tap(120, 120) == ACT_OS);
  start(1, 0); tap(1, 1); CHECK(tap(350, 120) == ACT_NONE);                             /* no copy: dead area */
  in.stock = STOCK_CHECKING; CHECK(tap(350, 120) == ACT_NONE);
  in.stock = STOCK_READY; CHECK(tap(350, 120) == ACT_NONE && m.confirm); CHECK(tap(120, 120) == ACT_STOCK);
  start(1, 0); tap(1, 1); in.stock = STOCK_READY; tap(350, 120); CHECK(tap(350, 120) == ACT_NONE && !m.confirm && m.sel == DB_OS);
  tap(350, 120); CHECK(tap(120, 200) == ACT_NONE && !m.confirm); CHECK(tap(120, 120) == ACT_OS);
  start(1, 0); tap(1, 1); in.stock = STOCK_READY; tap(350, 120); CHECK(run(DB_MENU_IDLE_MS + 20) == ACT_OS);
  start(1, 0); tap(1, 1); in.stock = STOCK_READY; tap(350, 120); in.stock = STOCK_NONE; run(10); CHECK(!m.confirm); CHECK(tap(120, 120) == ACT_OS);
  start(1, 0); tap(1, 1); in.stock = STOCK_READY; tap(350, 120); key(200); CHECK(!m.confirm); CHECK(tap(120, 120) == ACT_OS);
  start(1, 0); tap(1, 1); in.stock = STOCK_READY;                                       /* one bad spot never starts it */
  { int a = 0; while (!a) a = tap(350, 120); CHECK(a == ACT_OS); }
  start(1, 0); tap(1, 1); in.stock = STOCK_READY; CHECK(tap(120, 200) == ACT_MON_MENU);
  start(1, 0); tap(1, 1); in.stock = STOCK_READY;                                       /* slide off the button */
  in.pen = PEN_DOWN; run(10); in.x0 = 350; in.y0 = 120; in.x = 120; in.y = 120; in.pen = PEN_TAP; CHECK(run(10) == ACT_NONE);
  start(1, 0); tap(1, 1); in.stock = STOCK_READY; CHECK(run(DB_MENU_IDLE_MS + 20) == ACT_OS);  /* idle: default */
  start(1, 0); tap(1, 1);                                                               /* noisy panel: capped */
  { int a = 0; while (!a && in.ms < 2 * DB_MENU_MAX_MS) a = tap(1, 1); CHECK(a == ACT_OS && in.ms < DB_MENU_MAX_MS + 3000); }
  start(1, 0); in.key = 1; CHECK(run(1000) == ACT_NONE && m.state == ST_MENU); CHECK(run(1500) == ACT_MON_KEY);
  start(1, 0); in.stock = STOCK_READY; CHECK(key(200) == ACT_NONE); CHECK(m.sel == DB_OS);
  CHECK(key(200) == ACT_NONE); CHECK(m.sel == DB_STOCK); CHECK(key(2000) == ACT_STOCK);
  start(1, 0); in.stock = STOCK_READY; key(200); key(200); in.stock = STOCK_NONE; run(10); CHECK(m.sel == DB_OS);
  start(1, 0); key(200); key(200); CHECK(m.sel == DB_MON); key(200); CHECK(m.sel == DB_OS); CHECK(key(1500) == ACT_OS);
  /* a short press released while the loop was busy is not a hold; a real hold across the gap still works */
  start(1, 0); in.stock = STOCK_READY; key(200); key(200); in.key = 1; run(30); in.ms += 1500; in.key = 0;
  CHECK(run(100) == ACT_NONE && m.sel == DB_MON);
  start(1, 0); in.stock = STOCK_READY; key(200); key(200); in.key = 1; run(30); in.ms += 1500; CHECK(run(500) == ACT_NONE);
  CHECK(run(600) == ACT_STOCK);
  start(1, 0); in.key = 1; run(100); in.ms += 3000; CHECK(run(100) == ACT_NONE); in.key = 0; run(50); CHECK(m.state == ST_MENU);
  /* failed start: the menu reopens, the still-held key does nothing, NuttX follows */
  start(1, 0); in.stock = STOCK_READY; key(200); key(200); in.key = 1; CHECK(run(2000) == ACT_STOCK);
  db_menu_open(&m, in.ms); in.stock = STOCK_NONE; CHECK(run(DB_MENU_IDLE_MS + 20) == ACT_OS);
  start(1, 1); CHECK(m.state == ST_MENU); CHECK(run(DB_MENU_IDLE_MS + 20) == ACT_MON_TIMEOUT);  /* from the monitor */
  start(0, 1); CHECK(tap(120, 120) == ACT_NONE); CHECK(m.sel == DB_MON);                /* no payload */
  /* factory loader: only when available, needs the second tap elsewhere, never on its own */
  start(1, 0); tap(1, 1); CHECK(tap(350, 200) == ACT_NONE && !m.confirm);
  in.loader = 1; CHECK(tap(350, 200) == ACT_NONE && m.confirm == DB_LOADER); CHECK(tap(120, 120) == ACT_LOADER);
  start(1, 0); in.loader = 1; in.stock = STOCK_NONE; tap(1, 1); tap(350, 200); CHECK(tap(350, 200) == ACT_NONE && !m.confirm);
  tap(350, 200); CHECK(tap(350, 120) == ACT_NONE && !m.confirm); CHECK(tap(120, 120) == ACT_OS);
  start(1, 0); in.loader = 1; tap(1, 1); { int a = 0; while (!a) a = tap(350, 200); CHECK(a == ACT_OS); }
  start(1, 0); in.loader = 1; tap(1, 1); tap(350, 200); CHECK(run(DB_MENU_IDLE_MS + 20) == ACT_OS);
  start(1, 0); in.loader = 1; key(200); key(200); key(200); CHECK(m.sel == DB_LOADER); CHECK(key(1500) == ACT_LOADER);
}

int main(void)
{
  t_header(); t_image(); t_touch(); t_pen(); t_menu();
  printf(fails ? "%d FAILED\n" : "dualboot.h: all ok\n", fails);
  return !!fails;
}
