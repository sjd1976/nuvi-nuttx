/* Boot menu screen (entries and their rectangles: dualboot.h).  A smaller screen defines BM_* first. */
#ifndef BM_MSG_Y0
#define BM_TOP      42
#define BM_MSG_Y0   43                             /* question: band and text */
#define BM_MSG_Y1   72
#define BM_MSG_Y    50
#define BM_MSG_X    16
#define BM_BIG_DY   26                             /* text inside the two large buttons */
#define BM_SMALL_DY 60
#define BM_ORIGINAL "original Garmin software"
#endif
static void bs_centre(const struct db_rect *r, int y, const char *s, uint16_t c, uint16_t bg, int big) {
    int n = 0; while (s[n]) n++;
    bs_text((r->x0 + r->x1 - n * (big ? FONT24_W : FONT16_W)) / 2, y, s, c, bg, big);
}

static void bs_button(int e, int sel, int on, const char *big, const char *small) {
    const struct db_rect *r = &db_btn[e];
    uint16_t edge = sel ? BS_CYAN : BS_LINE, bg = on ? BS_PANEL : BS_BG;
    bs_fill(r->x0, r->y0, r->x1, r->y1, on ? edge : BS_BG);
    if (on) { int w = sel ? 3 : 1; bs_fill(r->x0 + w, r->y0 + w, r->x1 - w, r->y1 - w, bg); }
    if (small) {
        if (on) bs_centre(r, r->y0 + BM_BIG_DY, big, BS_TEXT, bg, 1);     /* not available: only the reason */
        bs_centre(r, r->y0 + BM_SMALL_DY, small, BS_DIM, bg, 0);
    } else bs_centre(r, (r->y0 + r->y1) / 2 - 8, big, BS_TEXT, bg, 0);
}

static void bs_menu_message(const char *s, uint16_t c) {
    bs_fill(0, BM_MSG_Y0, W, BM_MSG_Y1, BS_BG);
    bs_text(BM_MSG_X, BM_MSG_Y, s, c, BS_BG, 0);
}

static void bs_menu_frame(void) {
    bs_fill(0, BM_TOP, W, H, BS_BG);
    bs_footer(BS_FOOTER_MENU);
}

static void bs_menu_entries(int sel, int os, int stock, const char *stock_text, int loader, int confirm) {
    bs_menu_message(confirm == DB_LOADER ? "Start Garmin's USB update loader?" : confirm ? "Start the " BM_ORIGINAL "?" : "What do you want to start?", BS_TEXT);
    if (confirm) {
        bs_button(DB_OS, 1, 1, "YES", confirm == DB_LOADER ? "start the loader" : "start Garmin");
        bs_button(DB_STOCK, 0, 1, "NO", "back");
        bs_button(DB_MON, 0, 1, "back", 0);
        if (db_btn[DB_LOADER].x1) bs_button(DB_LOADER, 0, 1, "back", 0);
        return;
    }
    bs_button(DB_OS, sel == DB_OS, os, "NUTTX", os ? "default" : "no NuttX in this image");
    bs_button(DB_STOCK, sel == DB_STOCK, stock, "GARMIN", stock_text);
    bs_button(DB_MON, sel == DB_MON, 1, "USB monitor (for a PC)", 0);
    if (db_btn[DB_LOADER].x1) bs_button(DB_LOADER, sel == DB_LOADER, loader, loader ? "Factory loader" : "", 0);
}
