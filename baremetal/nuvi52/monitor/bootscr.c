/* Boot screen of the monitor (v11): text UI on the 480x272 RGB565 framebuffer.
 * Included by main.c (device) and tools/bootscr_preview.c (PC preview), which
 * define FB, W and H first.  No libc: everything here is freestanding.
 */
#include "font.h"

#define RGB(r, g, b) (uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))
#define C_BG     RGB(0x05, 0x09, 0x0e)
#define C_GRID   RGB(0x0c, 0x16, 0x20)
#define C_PANEL  RGB(0x0a, 0x12, 0x1a)
#define C_LINE   RGB(0x1d, 0x3a, 0x4c)
#define C_DIM    RGB(0x6a, 0x7c, 0x8c)
#define C_TEXT   RGB(0xe4, 0xec, 0xf2)
#define C_CYAN   RGB(0x3c, 0xd2, 0xff)
#define C_AMBER  RGB(0xff, 0xb3, 0x2a)
#define C_OK     RGB(0x45, 0xdb, 0x86)
#define C_ERR    RGB(0xff, 0x5c, 0x5c)
#define C_HOST   RGB(0x6a, 0xa6, 0xff)

static void fill(int x0, int y0, int x1, int y1, uint16_t c) {
    for (int y = y0; y < y1; y++) { volatile uint16_t *r = FB + y * W; for (int x = x0; x < x1; x++) r[x] = c; }
}

static uint16_t blend(uint16_t fg, uint16_t bg, unsigned a) {      /* a = 0..15 */
    unsigned r = (((fg >> 11) & 31) * a + ((bg >> 11) & 31) * (15 - a)) / 15;
    unsigned g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (15 - a)) / 15;
    unsigned b = ((fg & 31) * a + (bg & 31) * (15 - a)) / 15;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* Draw a string; big = 12x24 font, else 8x16.  Returns the x after the text. */
static int text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int big) {
    const uint8_t *font = big ? g_font24 : g_font16;
    int cw = big ? FONT24_W : FONT16_W, ch = big ? FONT24_H : FONT16_H;
    uint16_t lut[16];
    for (unsigned a = 0; a < 16; a++) lut[a] = blend(fg, bg, a);
    for (; *s; s++, x += cw) {
        unsigned c = (unsigned char)*s;
        if (c < 0x20 || c > 0x7e) c = '?';
        if (x + cw > W) break;
        const uint8_t *g = font + (c - 0x20) * (cw * ch / 2);
        for (int yy = 0; yy < ch; yy++) {
            volatile uint16_t *r = FB + (y + yy) * W + x;
            for (int xx = 0; xx < cw; xx += 2) {
                uint8_t b = *g++;
                r[xx] = lut[b >> 4]; r[xx + 1] = lut[b & 15];
            }
        }
    }
    return x;
}

static char *utoa_dec(char *p, uint32_t v, int group) {           /* writes digits, returns end */
    char t[16]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = n - 1; i >= 0; i--) { *p++ = t[i]; if (group && i && i % 3 == 0) *p++ = ','; }
    *p = 0; return p;
}

static char *utoa_hex(char *p, uint32_t v, int digits) {
    *p++ = '0'; *p++ = 'x';
    for (int i = digits - 1; i >= 0; i--) *p++ = "0123456789abcdef"[(v >> (4 * i)) & 15];
    *p = 0; return p;
}

static char *cat(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }

/* ---- layout ---- */
#define ROW_Y(i)   (60 + (i) * 22)
#define VAL_X      112
#define BAR_X0     16
#define BAR_X1     464
#define BAR_Y0     238
#define BAR_Y1     246

static void label_row(int i, const char *label) {
    text(24, ROW_Y(i), label, C_DIM, C_PANEL, 0);
}

static void bs_frame(void) {
    fill(0, 0, W, H, C_BG);
    for (int y = 0; y < H; y += 16) fill(0, y, W, y + 1, C_GRID);     /* faint grid */
    for (int x = 0; x < W; x += 16) fill(x, 0, x + 1, H, C_GRID);
    fill(0, 0, W, 40, C_BG);                                          /* title band */
    fill(0, 40, W, 41, C_LINE);
    fill(0, 41, W, 42, C_CYAN);
    int x = text(16, 8, "NUVI 52", C_CYAN, C_BG, 1);
    text(x + 12, 14, "BOOT MONITOR v11", C_DIM, C_BG, 0);
    text(W - 16 - 19 * FONT16_W, 14, "MT3351 / ARM1136J-S", C_DIM, C_BG, 0);
    fill(12, 52, W - 12, 52 + 6 * 22 + 6, C_PANEL);                   /* info panel */
    fill(12, 52, 14, 52 + 6 * 22 + 6, C_CYAN);
}

struct bs_info { uint32_t mon_bytes, os_bytes, vectors_ok; };

static void bs_info_rows(const struct bs_info *in) {
    char b[64], *p;
    label_row(0, "CPU");
    text(VAL_X, ROW_Y(0), "ARM1136J-S  468 MHz  MMU off", C_TEXT, C_PANEL, 0);
    label_row(1, "MEMORY");
    text(VAL_X, ROW_Y(1), "32 MB DDR at 0x10000000", C_TEXT, C_PANEL, 0);
    label_row(2, "VECTORS");
    text(VAL_X, ROW_Y(2), in->vectors_ok ? "ITCM 0x0  IRQ 8 usb  IRQ 39 tick" : "ITCM check FAILED - polled mode",
         in->vectors_ok ? C_TEXT : C_ERR, C_PANEL, 0);
    label_row(3, "SYSTEM");
    p = cat(b, "region 0x0e  monitor ");
    p = utoa_dec(p, in->mon_bytes, 1);
    cat(p, " B");
    text(VAL_X, ROW_Y(3), b, C_TEXT, C_PANEL, 0);
    label_row(4, "PAYLOAD");
    if (in->os_bytes) {
        p = cat(b, "NuttX ");
        p = utoa_dec(p, in->os_bytes, 1);
        p = cat(p, " B -> ");
        utoa_hex(p, 0x10800000u, 8);
    } else cat(b, "none (monitor only)");
    text(VAL_X, ROW_Y(4), b, in->os_bytes ? C_TEXT : C_DIM, C_PANEL, 0);
    label_row(5, "USB");
}

/* USB / monitor state pills on the USB row, i = old status-square index:
   0 power-up 1 bus reset 2 setup 3 address 4 configured 5 heartbeat sent  (6, 7 unused here) */
static const char *const g_pill[6] = { "PWR", "RESET", "SETUP", "ADDR", "CONFIG", "LINK" };

static void bs_pill(int i, int on) {
    if (i < 0 || i > 5) return;
    int x = VAL_X;
    for (int k = 0; k < i; k++) { const char *s = g_pill[k]; int n = 0; while (s[n]) n++; x += n * FONT16_W + 22; }
    const char *s = g_pill[i]; int n = 0; while (s[n]) n++;
    int y = ROW_Y(5) - 2, x1 = x + n * FONT16_W + 12;
    uint16_t c = on ? C_OK : C_LINE;
    fill(x, y, x1, y + 20, c);
    if (!on) fill(x + 1, y + 1, x1 - 1, y + 19, C_PANEL);
    text(x + 6, y + 2, s, on ? C_BG : C_DIM, on ? C_OK : C_PANEL, 0);
}

/* Bottom area: one status line + progress bar. */
static void bs_status_line(const char *s, uint16_t c) {
    fill(16, 208, W - 16, 230, C_BG);
    text(16, 210, s, c, C_BG, 0);
}

static void bs_bar(uint32_t num, uint32_t den, uint16_t c) {
    int x = BAR_X0 + (int)((uint64_t)(BAR_X1 - BAR_X0) * num / (den ? den : 1));
    fill(BAR_X0, BAR_Y0, x, BAR_Y1, c);
    fill(x, BAR_Y0, BAR_X1, BAR_Y1, C_PANEL);
}

static void bs_countdown(uint32_t left_ms) {                       /* "AUTOBOOT  NuttX in 2.4 s" */
    char b[64], *p = cat(b, "AUTOBOOT  NuttX in ");
    p = utoa_dec(p, left_ms / 1000, 0); *p++ = '.'; p = utoa_dec(p, (left_ms / 100) % 10, 0);
    cat(p, " s");
    bs_status_line(b, C_AMBER);
}

static void bs_footer(const char *s) {
    fill(0, 254, W, H, C_BG);
    text(16, 255, s, C_DIM, C_BG, 0);
}

static void bs_fatal(int code) {                                    /* unexpected exception */
    static const char *const nm[8] = { "RESET", "UNDEFINED INSTRUCTION", "SWI", "PREFETCH ABORT",
                                       "DATA ABORT", "RESERVED", "IRQ", "FIQ" };
    fill(0, 200, W, H, C_ERR);
    text(16, 210, "MONITOR HALTED - EXCEPTION", C_BG, C_ERR, 0);
    text(16, 232, nm[code & 7], C_BG, C_ERR, 1);
}
