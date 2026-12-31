/* Boot screen for the 480x272 units (52, 1390): title, info panel, USB pills, status line, countdown and menu.
 * The monitor's bootscr.c defines FB, W, H, BS_NAME, BS_MONITOR, BS_CHIP and BS_FOOTER_MON first, includes
 * common/dualboot.h (menu entries), and adds its own info rows and exception screen.  Freestanding: no libc. */
#include "bootui.h"

/* ---- layout ---- */
#define BS_ROW_Y(i)  (60 + (i) * 22)
#define BS_VAL_X     112
#define BS_BAR_X0    16
#define BS_BAR_X1    464
#define BS_BAR_Y0    238
#define BS_BAR_Y1    246

static void bs_label_row(int i, const char *label) {
    bs_text(24, BS_ROW_Y(i), label, BS_DIM, BS_PANEL, 0);
}

static void bs_frame(void) {
    bs_fill(0, 0, W, H, BS_BG);
    for (int y = 0; y < H; y += 16) bs_fill(0, y, W, y + 1, BS_GRID);     /* faint grid */
    for (int x = 0; x < W; x += 16) bs_fill(x, 0, x + 1, H, BS_GRID);
    bs_fill(0, 0, W, 40, BS_BG);                                          /* title band */
    bs_fill(0, 40, W, 41, BS_LINE);
    bs_fill(0, 41, W, 42, BS_CYAN);
    int x = bs_text(16, 8, BS_NAME, BS_CYAN, BS_BG, 1);
    bs_text(x + 12, 14, BS_MONITOR, BS_DIM, BS_BG, 0);
    bs_text(W - 16 - (int)(sizeof BS_CHIP - 1) * FONT16_W, 14, BS_CHIP, BS_DIM, BS_BG, 0);
    bs_fill(12, 52, W - 12, 52 + 6 * 22 + 6, BS_PANEL);                   /* info panel */
    bs_fill(12, 52, 14, 52 + 6 * 22 + 6, BS_CYAN);
}

/* USB / monitor state pills on the USB row:
   0 USB on (1390: GPIO 29 enable; soft connect) 1 bus reset 2 setup 3 address 4 configured 5 host command */
static const char *const g_bs_pill[6] = { "PWR", "RESET", "SETUP", "ADDR", "CONFIG", "LINK" };

static void bs_pill(int i, int on) {
    if (i < 0 || i > 5) return;
    int x = BS_VAL_X;
    for (int k = 0; k < i; k++) { const char *s = g_bs_pill[k]; int n = 0; while (s[n]) n++; x += n * FONT16_W + 22; }
    const char *s = g_bs_pill[i]; int n = 0; while (s[n]) n++;
    int y = BS_ROW_Y(5) - 2, x1 = x + n * FONT16_W + 12;
    uint16_t c = on ? BS_OK : BS_LINE;
    bs_fill(x, y, x1, y + 20, c);
    if (!on) bs_fill(x + 1, y + 1, x1 - 1, y + 19, BS_PANEL);
    bs_text(x + 6, y + 2, s, on ? BS_BG : BS_DIM, on ? BS_OK : BS_PANEL, 0);
}

/* small activity dot in the title band (host traffic) */
static void bs_dot(uint16_t c) { bs_fill(W - 10, 17, W - 4, 23, c); }

/* Bottom area: one status line + progress bar. */
static void bs_status_line(const char *s, uint16_t c) {
    bs_fill(16, 194, W - 16, 232, BS_BG);
    bs_text(16, 210, s, c, BS_BG, 0);
}

static void __attribute__((unused)) bs_status_hex(const char *s, uint32_t v, uint16_t c) {   /* "text 0x12345678" */
    char b[64], *p = bs_cat(b, s);
    p = bs_cat(p, "0x");
    bs_hex(p, v, 8);
    bs_status_line(b, c);
}

static void bs_bar(uint32_t num, uint32_t den, uint16_t c) {
    int x = BS_BAR_X0 + (int)((uint64_t)(BS_BAR_X1 - BS_BAR_X0) * num / (den ? den : 1));
    if (x > BS_BAR_X1) x = BS_BAR_X1;
    bs_fill(BS_BAR_X0, BS_BAR_Y0, x, BS_BAR_Y1, c);
    bs_fill(x, BS_BAR_Y0, BS_BAR_X1, BS_BAR_Y1, BS_PANEL);
}

static void bs_footer(const char *s) {
    bs_fill(0, 254, W, H, BS_BG);
    bs_text(16, 255, s, BS_DIM, BS_BG, 0);
}

#define BS_FOOTER_MENU "power key: press = next, hold = start   touch: tap"

/* countdown: what to do in big letters, the time below the bar */
static void bs_prompt(void) {
    static const char t[] = "Touch for boot options";
    bs_status_line("", BS_TEXT);
    bs_text((W - (int)(sizeof t - 1) * FONT24_W) / 2, 201, t, BS_CYAN, BS_BG, 1);
    bs_footer("");
}
static void bs_countdown(uint32_t left_ms) {                       /* "NuttX starts in 4.8 s" */
    char b[64], *p = bs_cat(b, "NuttX starts in ");
    p = bs_dec(p, left_ms / 1000, 0); *p++ = '.'; p = bs_dec(p, (left_ms / 100) % 10, 0);
    bs_cat(p, " s ");
    bs_text(16, 255, b, BS_AMBER, BS_BG, 0);
}

static void bs_monitor(const char *why, uint16_t c) {
    bs_status_line(why, c);
    bs_bar(1, 1, c);
    bs_footer(BS_FOOTER_MON);
}

#include "bootmenu.h"
