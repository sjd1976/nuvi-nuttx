/* Countdown, boot menu and the slot loader behind it, shared by the 52 and the 1390 monitor (single main loop).
 * The monitor's main.c defines before including it:
 *   BF_NOW() BF_MS(t0)                    a timer value, and the milliseconds since such a value
 *   BF_KEY() BF_CMDS() BF_WAIT_2S()       power key level, number of PC commands so far, 2 s pause
 *   BF_COLD()                             the hardware is as the preboot loader left it
 *   BF_DEV BF_CHECK_IMAGE(img, dev, slot) struct db_dev and the image check
 *   BF_CARD_INIT() BF_CARD_READ(s, d, n)  storage, < 0 = error
 *   BF_LOADER_OK() BF_START_LOADER()      factory loader entry (0 and nothing where there is none)
 * and provides main_poll(), have_os(), draw_home(), start_os(), start_stock(), pen_poll(), pen, menu_up. */
#ifndef BOOTFLOW_H
#define BOOTFLOW_H

static int menu_up;
static struct db_pen pen;
static int boot_ui(int from_monitor);
static void main_poll(void);
static int have_os(void);
static void draw_home(void);
static void start_os(void);
static void start_stock(void);
static int pen_poll(void);

/* ---------- the copy of the original firmware: found, loaded and checked in small steps while the menu is up ----------
 * A copy already in RAM (uploaded over USB, or loaded earlier) is used if it checks out, else the slot is read. */
#define LD_SECT 16u                                /* sectors per step, ~3 ms: USB stays serviced */
enum { LD_BEGIN, LD_RAM, LD_OPEN, LD_READ, LD_DONE };
static struct { int st, reason; uint32_t pos, crc; struct db_slot s; } ld = { LD_DONE, DB_NO_MAGIC, 0, 0, { 0, 0, 0 } };
#define STAGE_H ((volatile uint32_t *)STAGE_HDR)
#define STAGE_I ((volatile uint32_t *)STAGE_IMG)

static void ld_next(int st) { ld.st = st; ld.pos = 0; ld.crc = 0xffffffffu; }
static void ld_done(int reason) { ld.st = LD_DONE; ld.reason = reason; }

static void ld_step(void)
{
  uint32_t n = ld.s.len - ld.pos;
  if (n > LD_SECT * 512u) n = LD_SECT * 512u;
  switch (ld.st) {
  case LD_BEGIN:
    if (!BF_COLD()) ld_done(DB_NOT_COLD);
    else ld_next(db_check_header(STAGE_H, &BF_DEV, &ld.s) == DB_OK ? LD_RAM : LD_OPEN);
    return;
  case LD_OPEN: {
    int e = BF_CARD_INIT() < 0 || BF_CARD_READ(SLOT_FIRST, STAGE_H, 1) < 0 ? DB_READ_ERR :
            db_check_header(STAGE_H, &BF_DEV, &ld.s);
    if (e) ld_done(e); else ld_next(LD_READ);
    return;
  }
  case LD_READ:
    if (BF_CARD_READ(SLOT_FIRST + 1 + ld.pos / 512, STAGE_I + ld.pos / 4, (n + 511) / 512) < 0) {
      ld_done(DB_READ_ERR); return;
    }
    /* fall through */
  case LD_RAM:
    ld.crc = db_crc_words(ld.crc, STAGE_I + ld.pos / 4, n / 4);
    ld.pos += n;
    if (ld.pos < ld.s.len) return;
    n = ~ld.crc != ld.s.crc ? DB_BAD_CRC : (uint32_t)BF_CHECK_IMAGE(STAGE_I, &BF_DEV, &ld.s);
    if (n && ld.st == LD_RAM) ld_next(LD_OPEN); else ld_done((int)n);
    return;
  default:
    return;
  }
}
static int ld_state(void) { return ld.st != LD_DONE ? STOCK_CHECKING : ld.reason == DB_OK ? STOCK_READY : STOCK_NONE; }

static const char *ld_text(void)
{
  switch (ld.st == LD_DONE ? ld.reason : -1) {
  case -1:           return "looking for a Garmin copy";
  case DB_OK:        return "original software";
  case DB_NO_MAGIC:  return "no Garmin copy installed";
  case DB_READ_ERR:  return "Garmin: storage read error";
  case DB_BAD_CRC:   return "Garmin copy damaged (CRC)";
  case DB_NOT_COLD:  return "Garmin: power off/on first";
  default:           return "Garmin copy not usable";
  }
}

/* Countdown and boot menu.  Returns (ACT_*) when we are to stay in the monitor. */
static int boot_ui(int from_monitor)
{
  struct db_menu m;
  uint32_t t0 = BF_NOW(), ms, last_ms = 0, cmd0 = BF_CMDS(), drawn = ~0u;
  int os = have_os();
  db_menu_init(&m, 0, os, from_monitor, BF_KEY());
  if (!from_monitor) bs_prompt();
  for (;;) {
    main_poll();
    ms = BF_MS(t0);
    if (menu_up) ld_step();
    if (ms - last_ms < 10) continue;
    last_ms = ms;
    struct db_in in = { ms, BF_KEY(), pen_poll(), pen.x, pen.y, pen.x0, pen.y0, BF_CMDS() != cmd0, ld_state(), BF_LOADER_OK() };
    int act = db_menu_step(&m, &in);
    switch (act) {
    case ACT_OS:
      if (menu_up) draw_home();
      bs_footer("");
      start_os();
      return act;
    case ACT_STOCK:
      start_stock();                               /* back = refused: the menu stays, NuttX still starts by itself */
      db_menu_open(&m, ms);
      drawn = ~0u;
      continue;
    case ACT_LOADER:
      BF_START_LOADER();
      bs_menu_message("The factory loader could not be started", BS_ERR);
      BF_WAIT_2S();
      ld_next(LD_BEGIN);
      db_menu_open(&m, BF_MS(t0));
      drawn = ~0u;
      continue;
    case ACT_MON_KEY:
    case ACT_MON_HOST:
    case ACT_MON_MENU:
    case ACT_MON_TIMEOUT:
      if (menu_up) draw_home();
      if (act == ACT_MON_HOST) bs_monitor("MONITOR   host connected - autoboot cancelled", BS_HOST);
      else if (act == ACT_MON_KEY) bs_monitor("MONITOR   power key held - autoboot cancelled", BS_ERR);
      else bs_monitor("MONITOR   touch the screen for the boot menu", BS_HOST);
      return act;
    default:
      break;
    }
    if (m.state == ST_COUNTDOWN) {
      uint32_t left = DB_COUNTDOWN_MS - ms + 99;
      if (left / 100 != drawn) {                   /* redraw every 0.1 s only: keep USB serviced */
        drawn = left / 100; bs_countdown(left); bs_bar(ms, DB_COUNTDOWN_MS, BS_AMBER);
      }
      continue;
    }
    if (!menu_up) { menu_up = 1; ld_next(LD_BEGIN); bs_menu_frame(); drawn = ~0u; }
    uint32_t key = (uint32_t)(m.sel | ld.st << 4 | ld.reason << 8 | m.confirm << 16);
    if (key != drawn) { drawn = key; bs_menu_entries(m.sel, os, ld_state() == STOCK_READY, ld_text(), in.loader, m.confirm); }
  }
}
#endif
