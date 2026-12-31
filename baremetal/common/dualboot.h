/* Dual boot, device-independent part: slot header check, pen filter and boot-menu state machine.
 * No hardware access and no libc, so the monitors (and tools/nuvi1390/dualboot_test on a PC) share it.  The device
 * passes its own numbers in struct db_dev.  Used by the 52, 1390 and 200.
 *
 * Slot = one 512-byte header sector followed by the unmodified original image (padded to 512):
 *   0 magic "GSLT"   4 format 1       8 HWID          12 load address  16 image bytes   20 image crc32 (zlib)
 *  24 bytes the preboot loader would copy (up to the 0xA55A marker)   28 flags (0)      32 sha256 of the image
 *  64 text, NUL padded (32)          96..507 zero    508 crc32 of bytes 0..507 */
#ifndef DUALBOOT_H
#define DUALBOOT_H
#include <stdint.h>

#define DB_MAGIC    0x544c5347u                    /* "GSLT" */
#define DB_HDR_SIZE 512u

struct db_dev {
  uint32_t hwid, load, max_len;                    /* max_len = room for the image in the slot */
};
struct db_slot { uint32_t len, crc, copy_len; };

/* running CRC-32 (start 0xffffffff, invert at the end); word reads: SDRAM is uncached in the monitors */
static inline uint32_t db_crc_words(uint32_t c, const volatile uint32_t *p, uint32_t nwords)
{
  while (nwords--) {
    c ^= *p++;
    for (int k = 0; k < 32; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
  }
  return c;
}

/* 0 = usable header; else a reason code (db_reason) */
enum { DB_OK, DB_NO_MAGIC, DB_BAD_HDR, DB_BAD_DEVICE, DB_BAD_SIZE, DB_BAD_CRC, DB_BAD_IMAGE, DB_READ_ERR, DB_NOT_COLD };

static inline int db_check_header(const volatile uint32_t *h, const struct db_dev *d, struct db_slot *s)
{
  if (h[0] != DB_MAGIC) return DB_NO_MAGIC;
  if (~db_crc_words(0xffffffffu, h, 127) != h[127] || h[1] != 1 || h[7] != 0) return DB_BAD_HDR;
  if (h[2] != d->hwid || h[3] != d->load) return DB_BAD_DEVICE;
  /* whole words only; the marker (2 bytes) follows the copied part */
  if (h[4] < 0x100 || (h[4] & 3) || h[4] > d->max_len || h[6] < 0x100 || h[6] > h[4] - 2) return DB_BAD_SIZE;
  s->len = h[4]; s->crc = h[5]; s->copy_len = h[6];
  return DB_OK;
}

/* The 1390 loader's own checks on the image (pointers at +4 marker, +8 HWID), and copy_len agrees with it. */
static inline int db_check_image_1390(const volatile uint32_t *img, const struct db_dev *d, const struct db_slot *s)
{
  const volatile uint16_t *hw = (const volatile uint16_t *)img;
  uint32_t end = img[1] - d->load, id = img[2] - d->load;
  if (img[0] != 0xea000002u || end != s->copy_len || (end & 1) || (id & 1) || id < 16 || id > end - 2)
    return DB_BAD_IMAGE;
  return hw[end / 2] == 0xa55a && hw[id / 2] == d->hwid ? DB_OK : DB_BAD_IMAGE;
}

/* ---------- pen filter ----------
 * A panel that reads "pressed" from the start (stuck, shorted, finger still on the recovery corner) never
 * produces an event: DB_PEN_ARM released samples must come first. */
#define DB_PEN_ARM  3
#define DB_PEN_DOWN 2
#define DB_PEN_UP   3
enum { PEN_NONE, PEN_DOWN, PEN_TAP };
struct db_pen { int armed, down, nup, ndown, x, y, x0, y0; };

/* pos: 1 = x,y valid; pressed without a trusted position (light touch) neither confirms nor releases */
static inline int db_pen_step(struct db_pen *p, int pressed, int pos, int x, int y)
{
  if (!pressed) {
    p->ndown = 0;
    if (p->nup < 100) p->nup++;
    if (!p->armed) { if (p->nup >= DB_PEN_ARM) p->armed = 1; return PEN_NONE; }
    if (p->down && p->nup >= DB_PEN_UP) { p->down = 0; return PEN_TAP; }
    return PEN_NONE;
  }
  p->nup = 0;
  if (!p->armed || !pos) return PEN_NONE;
  p->x = x; p->y = y;
  if (p->down) return PEN_NONE;
  if (++p->ndown < DB_PEN_DOWN) return PEN_NONE;
  p->down = 1; p->x0 = x; p->y0 = y;
  return PEN_DOWN;
}

#ifndef DB_NO_TOUCH_MAP
/* raw 10-bit ADC -> 480x272, 16.16, with the 1390 panel's calibration.  The ADC's full scale is NOT the screen: a plain
 * 480/1024, 272/1024 mapping put taps on the lower buttons 35 px too high, inside the upper ones. */
static inline void db_touch_map(int rx, int ry, int *x, int *y)
{
  int a, b;
  rx = rx < 0 ? 0 : rx > 1023 ? 1023 : rx; ry = ry < 0 ? 0 : ry > 1023 ? 1023 : ry;
  a = (43125 * rx - 467 * ry - 6142131) >> 16; b = (453 * rx - 34700 * ry + 26365894) >> 16;
  *x = a < 0 ? 0 : a > 479 ? 479 : a;
  *y = b < 0 ? 0 : b > 271 ? 271 : b;
}
#endif

/* ---------- menu ---------- */
#define DB_COUNTDOWN_MS 5000u
#define DB_MENU_IDLE_MS 300000u                    /* forgotten menu: the default starts (battery); not shown */
#define DB_MENU_MAX_MS  600000u                    /* whatever the inputs do (noisy panel) */
#define DB_KEY_HOLD_MS  900u                       /* hold = start the selected entry */
#define DB_GAP_MS       500u                       /* longer between two steps = we were busy: a hold starts over */
#define DB_KEY_STAY_MS  2000u                      /* key held on since the countdown = stay in the monitor */

enum { DB_OS, DB_STOCK, DB_MON, DB_LOADER, DB_NENTRY };       /* entries, also the button numbers */
enum { ACT_NONE, ACT_OS, ACT_STOCK, ACT_MON_KEY, ACT_MON_HOST, ACT_MON_MENU, ACT_MON_TIMEOUT, ACT_LOADER };
enum { ST_COUNTDOWN, ST_MENU };
enum { STOCK_CHECKING, STOCK_READY, STOCK_NONE };

struct db_rect { int x0, y0, x1, y1; };
#ifndef DB_LAYOUT                                   /* 480x272; a rectangle of all zeros = no such button */
#define DB_LAYOUT { 16, 74, 232, 176 }, { 248, 74, 464, 176 }, { 16, 188, 232, 226 }, { 248, 188, 464, 226 }
#endif
static const struct db_rect db_btn[DB_NENTRY] = { DB_LAYOUT };
static inline int db_hit(int x, int y)
{
  for (int i = 0; i < DB_NENTRY; i++)
    if (x >= db_btn[i].x0 && x < db_btn[i].x1 && y >= db_btn[i].y0 && y < db_btn[i].y1) return i;
  return -1;
}

struct db_menu {
  int state, has_os, from_monitor, sel;
  uint32_t t_open, t_input;
  int pen_fresh;                                   /* the pen went down while the menu was already open */
  int key, key_n, key_fresh;                       /* debounced level; counter; pressed since opening */
  int key_stay;                                    /* the menu was opened by the key: holding on = monitor */
  uint32_t t_key, t_last;
  int confirm;                                     /* DB_STOCK or DB_LOADER tapped: the left button now means yes */
};
struct db_in {
  uint32_t ms;                                     /* free-running milliseconds */
  int key, pen;                                    /* raw power key level, PEN_* */
  int x, y, x0, y0;                                /* release and press position of a PEN_TAP */
  int host, stock;                                 /* a PC command arrived; STOCK_* */
  int loader;                                      /* the factory loader can be started */
};

static inline void db_menu_open(struct db_menu *m, uint32_t ms)
{
  m->state = ST_MENU; m->sel = m->has_os ? DB_OS : DB_MON;
  m->t_open = m->t_input = m->t_key = m->t_last = ms; m->key_fresh = m->key_stay = m->pen_fresh = m->confirm = 0;
}
static inline void db_menu_init(struct db_menu *m, uint32_t ms, int has_os, int from_monitor, int key)
{
  m->has_os = has_os; m->from_monitor = from_monitor; m->key = from_monitor && key; m->key_n = 0;
  db_menu_open(m, ms);
  if (!from_monitor) m->state = ST_COUNTDOWN;
}
static inline int db_avail(const struct db_menu *m, int e, const struct db_in *in)
{
  return e == DB_MON || (e == DB_OS && m->has_os) || (e == DB_STOCK && in->stock == STOCK_READY) ||
         (e == DB_LOADER && in->loader);
}
static inline int db_act(int e)
{ return e == DB_OS ? ACT_OS : e == DB_STOCK ? ACT_STOCK : e == DB_LOADER ? ACT_LOADER : ACT_MON_MENU; }

static inline int db_menu_step(struct db_menu *m, const struct db_in *in)
{
  int edge = 0;
  if (in->host) return ACT_MON_HOST;
  if (!!in->key != m->key) { if (++m->key_n >= 2) { m->key = !!in->key; m->key_n = 0; edge = 1; } }
  else m->key_n = 0;
  if (in->ms - m->t_last > DB_GAP_MS) m->t_key = in->ms;
  m->t_last = in->ms;

  if (m->state == ST_COUNTDOWN) {
    if (in->pen == PEN_DOWN || m->key) {
      db_menu_open(m, in->ms); m->key_stay = m->key; return ACT_NONE;
    }
    return in->ms - m->t_open >= DB_COUNTDOWN_MS ? ACT_OS : ACT_NONE;
  }

  if (!db_avail(m, m->sel, in)) m->sel = m->has_os ? DB_OS : DB_MON;
  if (m->confirm && !db_avail(m, m->confirm, in)) m->confirm = 0;
  if (in->ms - m->t_open >= DB_MENU_MAX_MS || in->ms - m->t_input >= DB_MENU_IDLE_MS)
    return m->has_os && !m->from_monitor ? ACT_OS : ACT_MON_TIMEOUT;

  if (in->pen == PEN_DOWN) { m->t_input = in->ms; m->pen_fresh = 1; }
  if (in->pen == PEN_TAP && m->pen_fresh) {        /* pressed and released on the same entry */
    int e = db_hit(in->x, in->y);
    m->t_input = in->ms; m->pen_fresh = 0;
    if (e >= 0 && e == db_hit(in->x0, in->y0)) {
      /* the original firmware and the loader need a second tap in another place: a panel with one bad spot cannot start it */
      if (m->confirm) {
        int what = m->confirm;
        m->confirm = 0;
        if (e == DB_OS) return db_act(what);
        m->sel = m->has_os ? DB_OS : DB_MON;
      } else if (db_avail(m, e, in)) {
        if (e != DB_STOCK && e != DB_LOADER) return db_act(e);
        m->confirm = m->sel = e;
      }
    }
  }

  if (edge && m->key) { m->confirm = 0; m->key_fresh = 1; m->key_stay = 0; m->t_key = m->t_input = in->ms; }
  else if (edge && m->key_fresh) {                 /* short press: next entry */
    m->t_input = in->ms;
    do m->sel = (m->sel + 1) % DB_NENTRY; while (!db_avail(m, m->sel, in));
  } else if (m->key && in->key) {                  /* both: a release seen late must not count as a hold */
    if (m->key_fresh && in->ms - m->t_key >= DB_KEY_HOLD_MS) return db_act(m->sel);
    if (m->key_stay && in->ms - m->t_key >= DB_KEY_STAY_MS) return ACT_MON_KEY;
  }
  return ACT_NONE;
}
#endif
