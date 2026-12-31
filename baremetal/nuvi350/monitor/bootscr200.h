/* Screens of the start menu of the nuvi 200 and 350 (320x240), in the look of the 1390's.  FB, W and H come from the includer:
 * main.c (device) or preview200.c (PC). */
#define DB_LAYOUT   { 8, 58, 154, 130 }, { 166, 58, 312, 130 }, { 8, 142, 312, 180 }, { 0, 0, 0, 0 }
#define DB_NO_TOUCH_MAP
#include "../../common/dualboot.h"
#include "../../common/bootui.h"
#define BM_TOP      32
#define BM_MSG_Y0   33
#define BM_MSG_Y1   56
#define BM_MSG_Y    37
#define BM_MSG_X    8
#define BM_BIG_DY   14
#define BM_SMALL_DY 46
#define BM_ORIGINAL "original Garmin software"
#ifdef SDMENU                                      /* nuvi 350: everything comes from the SD card */
#define BS_FOOTER_MENU "button: short = next, hold = start"
#define S2_NAME     "NUVI 350"
#define S2_MEMORY   "32 MB RAM, runs from card"
#define S2_KEY      "touch or button = boot menu"
#elif defined(DUALBOOT350)
#define BS_FOOTER_MENU "button: short = next, hold = start"
#define S2_NAME     "NUVI 350"
#define S2_MEMORY   "32 MB RAM  2 GB flash"
#define S2_KEY      "touch or button = boot menu"
#else
#define BS_FOOTER_MENU "switch: short = next, hold = start"
#define S2_NAME     "NUVI 200"
#define S2_MEMORY   "32 MB RAM  512 MB flash"
#define S2_KEY      "touch or switch = boot menu"
#endif

#define S2_ROW(i)   (42 + (i) * 21)
#define S2_BAR_Y    190
#define S2_STAT_Y   203
#define S2_FOOT_Y   222

static int s2_menu;                                /* the menu is on the screen, else the start screen */
static int s2_x, s2_y; static uint16_t s2_c;       /* where a status text goes on */

static void bs_footer(const char *s) { bs_fill(0, S2_FOOT_Y - 1, W, H, BS_BG); bs_text(8, S2_FOOT_Y, s, BS_DIM, BS_BG, 0); }
#include "../../common/bootmenu.h"

static void s2_bar(uint32_t num, uint32_t den, uint16_t c) {
    int x = 8 + (int)((W - 16) * (num >> 6) / ((den >> 6) ? den >> 6 : 1));
    if (x > W - 8) x = W - 8;
    bs_fill(8, S2_BAR_Y, x, S2_BAR_Y + 7, c); bs_fill(x, S2_BAR_Y, W - 8, S2_BAR_Y + 7, BS_PANEL);
}

/* what is going on: the question line of the menu, or the big line of the start screen */
static void s2_message(const char *s, uint16_t c) {
    if (s2_menu) { bs_menu_message(s, c); return; }
    bs_fill(8, 153, W - 8, 186, BS_BG); bs_text(8, 162, s, c, BS_BG, 0);
}
static void s2_status(const char *s, uint16_t c) {
    bs_fill(8, S2_STAT_Y, W - 8, S2_STAT_Y + 16, BS_BG);
    s2_y = S2_STAT_Y; s2_c = c; s2_x = bs_text(8, s2_y, s, c, BS_BG, 0);
}
static void s2_add(const char *s) { s2_x = bs_text(s2_x, s2_y, s, s2_c, BS_BG, 0); }
static void s2_addhex(uint32_t v, int n) { char b[12]; bs_hex(b, v, n); s2_add(b); }

static void s2_row(int i, const char *label, const char *s, uint16_t c) {
    bs_fill(14, S2_ROW(i), W - 8, S2_ROW(i) + 16, BS_PANEL);
    bs_text(16, S2_ROW(i), label, BS_DIM, BS_PANEL, 0); bs_text(80, S2_ROW(i), s, c, BS_PANEL, 0);
}
static void s2_slot(int i, const char *label, const char *name, uint32_t bytes) {   /* 0 = nothing there */
    char b[48], *p = bs_cat(b, name);
    if (bytes) { p = bs_cat(p, "  "); p = bs_dec(p, bytes, 1); bs_cat(p, " B"); } else bs_cat(p, "  not found");
    s2_row(i, label, b, bytes ? BS_TEXT : BS_AMBER);
}

static void s2_home(const char *version, uint32_t os_bytes, uint32_t stock_bytes, const char *usb, uint16_t usb_c) {
    s2_menu = 0;
    bs_fill(0, 0, W, H, BS_BG);
    for (int y = 0; y < H; y += 16) bs_fill(0, y, W, y + 1, BS_GRID);
    for (int x = 0; x < W; x += 16) bs_fill(x, 0, x + 1, H, BS_GRID);
    bs_fill(0, 0, W, 30, BS_BG); bs_fill(0, 30, W, 31, BS_LINE); bs_fill(0, 31, W, 32, BS_CYAN);
    int x = bs_text(8, 3, S2_NAME, BS_CYAN, BS_BG, 1);
    bs_text(x + 12, 9, version, BS_DIM, BS_BG, 0);
    bs_fill(8, 37, W - 8, 37 + 5 * 21 + 6, BS_PANEL); bs_fill(8, 37, 10, 37 + 5 * 21 + 6, BS_CYAN);
    s2_row(0, "CPU", "OMAP16xx / ARM926EJ-S", BS_TEXT);
    s2_row(1, "MEMORY", S2_MEMORY, BS_TEXT);
#ifdef SDMENU
    s2_slot(2, "NUTTX", "NUTTX.IMG", os_bytes);
    s2_row(3, "GARMIN", "card out, then RESET", BS_TEXT); (void)stock_bytes;
#else
    s2_slot(2, "NUTTX", "slot A", os_bytes);
    s2_slot(3, "GARMIN", "slot B", stock_bytes);
#endif
    s2_row(4, "USB", usb, usb_c);
    bs_fill(0, 153, W, H, BS_BG);
}
static void s2_prompt(void) {
    static const char t[] = "Touch for boot options";
    bs_fill(0, 153, W, 186, BS_BG);
    bs_text((W - (int)(sizeof t - 1) * FONT24_W) / 2, 158, t, BS_CYAN, BS_BG, 1);
}
static void s2_countdown(uint32_t left_ms, uint32_t all_ms) {
    char b[48], *p = bs_cat(b, "NuttX starts in ");
    p = bs_dec(p, left_ms / 1000, 0); *p++ = '.'; p = bs_dec(p, (left_ms / 100) % 10, 0); bs_cat(p, " s ");
    bs_text(8, S2_STAT_Y, b, BS_AMBER, BS_BG, 0);
    s2_bar(all_ms - left_ms, all_ms, BS_AMBER);
}
static void s2_monitor(const char *s) {
    s2_message("USB monitor", BS_HOST); s2_status(s, BS_HOST); s2_bar(64, 64, BS_HOST); bs_footer(S2_KEY);
}
