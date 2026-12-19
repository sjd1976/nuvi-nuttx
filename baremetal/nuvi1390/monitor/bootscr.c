/* Boot screen of the m5 monitor: matches the nuvi 52 monitor v11 look (baremetal/nuvi52/monitor/bootscr.c),
 * adapted to the 1390 (STA2062 / ARM926EJ-S, 64 MB SDRAM, USB 1209:0002, HWID 972).
 * Included by main.c (device) and preview.c (PC preview), which define FB, W and H first and provide
 * font.h (DejaVu Sans Mono 8x16 + 12x24, 4 bpp, from the 52's tools/mkfont.py).  Freestanding: no libc.
 * Own BS_ palette and bs_ helpers so it can sit next to common/console.h (which has its own C_* / blend).
 */
#ifndef FONT16_W                /* font.h has no include guard; console.h may have it already */
#include "font.h"
#endif

#define BS_RGB(r, g, b) (uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))
#define BS_BG     BS_RGB(0x05, 0x09, 0x0e)
#define BS_GRID   BS_RGB(0x0c, 0x16, 0x20)
#define BS_PANEL  BS_RGB(0x0a, 0x12, 0x1a)
#define BS_LINE   BS_RGB(0x1d, 0x3a, 0x4c)
#define BS_DIM    BS_RGB(0x6a, 0x7c, 0x8c)
#define BS_TEXT   BS_RGB(0xe4, 0xec, 0xf2)
#define BS_CYAN   BS_RGB(0x3c, 0xd2, 0xff)
#define BS_AMBER  BS_RGB(0xff, 0xb3, 0x2a)
#define BS_OK     BS_RGB(0x45, 0xdb, 0x86)
#define BS_ERR    BS_RGB(0xff, 0x5c, 0x5c)
#define BS_HOST   BS_RGB(0x6a, 0xa6, 0xff)

static void bs_fill(int x0, int y0, int x1, int y1, uint16_t c) {
    for (int y = y0; y < y1; y++) { volatile uint16_t *r = FB + y * W; for (int x = x0; x < x1; x++) r[x] = c; }
}

static uint16_t bs_blend(uint16_t fg, uint16_t bg, unsigned a) {   /* a = 0..15 */
    unsigned r = (((fg >> 11) & 31) * a + ((bg >> 11) & 31) * (15 - a)) / 15;
    unsigned g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (15 - a)) / 15;
    unsigned b = ((fg & 31) * a + (bg & 31) * (15 - a)) / 15;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* Draw a string; big = 12x24 font, else 8x16.  Returns the x after the text. */
static int bs_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int big) {
    const uint8_t *font = big ? g_font24 : g_font16;
    int cw = big ? FONT24_W : FONT16_W, ch = big ? FONT24_H : FONT16_H;
    uint16_t lut[16];
    for (unsigned a = 0; a < 16; a++) lut[a] = bs_blend(fg, bg, a);
    for (; *s; s++, x += cw) {
        unsigned c = (unsigned char)*s;
        if (c < 0x20 || c > 0x7e) c = '?';
        if (x + cw > W) break;
        const uint8_t *g = font + (c - 0x20) * (unsigned)(cw * ch / 2);
        for (int yy = 0; yy < ch; yy++) {
            volatile uint16_t *row = FB + (y + yy) * W + x;
            for (int xx = 0; xx < cw; xx += 2) {
                uint8_t v = *g++;
                row[xx] = lut[v >> 4];
                row[xx + 1] = lut[v & 15];
            }
        }
    }
    return x;
}

static char *bs_dec(char *p, uint32_t v, int group) {              /* digits (1,234,567 if group) */
    char t[16]; int n = 0;
    do { if (group && n % 4 == 3) t[n++] = ','; t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) *p++ = t[--n];
    *p = 0; return p;
}
static char *bs_hex(char *p, uint32_t v, int digits) {
    for (int i = digits - 1; i >= 0; i--) *p++ = "0123456789abcdef"[(v >> (4 * i)) & 15];
    *p = 0; return p;
}
static char *bs_cat(char *p, const char *s) { while (*s) *p++ = *s++; *p = 0; return p; }

/* ---- layout (as the 52) ---- */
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
    int x = bs_text(16, 8, "NUVI 1390", BS_CYAN, BS_BG, 1);
    bs_text(x + 12, 14, "BOOT MONITOR m5", BS_DIM, BS_BG, 0);
    bs_text(W - 16 - 20 * FONT16_W, 14, "STA2062 / ARM926EJ-S", BS_DIM, BS_BG, 0);
    bs_fill(12, 52, W - 12, 52 + 6 * 22 + 6, BS_PANEL);                   /* info panel */
    bs_fill(12, 52, 14, 52 + 6 * 22 + 6, BS_CYAN);
}

struct bs_info {
    int mmu;                    /* bringup_mmu_off(): 0 turned off, 1 was off, -1 left on */
    int vectors_ok;
    uint32_t img_bytes;         /* region 0x0e image length the loader copied (m5 + payload) */
    uint32_t os_bytes;          /* NuttX payload length, 0 = none */
    uint32_t os_load;
    int warm;                   /* warm restart from NuttX */
};

static void bs_info_rows(const struct bs_info *in) {
    char b[64], *p;
    bs_label_row(0, "CPU");
    bs_text(BS_VAL_X, BS_ROW_Y(0), in->mmu < 0 ? "ARM926EJ-S  351 MHz  MMU LEFT ON" :
            "ARM926EJ-S  351 MHz  MMU off", in->mmu < 0 ? BS_ERR : BS_TEXT, BS_PANEL, 0);
    bs_label_row(1, "MEMORY");
    bs_text(BS_VAL_X, BS_ROW_Y(1), "64 MB SDRAM at 0x0  RAM 01000000-03e00000", BS_TEXT, BS_PANEL, 0);
    bs_label_row(2, "VECTORS");
    bs_text(BS_VAL_X, BS_ROW_Y(2), in->vectors_ok ? "0x0  polled USB  timer 3.25 MHz" :
            "vector check FAILED", in->vectors_ok ? BS_TEXT : BS_ERR, BS_PANEL, 0);
    bs_label_row(3, "SYSTEM");
    p = bs_cat(b, "region 0x0e  HWID 972  image ");
    p = bs_dec(p, in->img_bytes, 1);
    bs_cat(p, " B");                 /* warm restart: shown in the status line */
    bs_text(BS_VAL_X, BS_ROW_Y(3), b, BS_TEXT, BS_PANEL, 0);
    bs_label_row(4, "PAYLOAD");
    if (in->os_bytes) {
        p = bs_cat(b, "NuttX ");
        p = bs_dec(p, in->os_bytes, 1);
        p = bs_cat(p, " B -> ");
        bs_hex(p, in->os_load, 8);
    } else bs_cat(b, "none (monitor only)");
    bs_text(BS_VAL_X, BS_ROW_Y(4), b, in->os_bytes ? BS_TEXT : BS_DIM, BS_PANEL, 0);
    bs_label_row(5, "USB");
}

/* USB / monitor state pills on the USB row:
   0 USB on (GPIO 29 enable + soft connect) 1 bus reset 2 setup 3 address 4 configured 5 host command */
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
    bs_fill(16, 208, W - 16, 230, BS_BG);
    bs_text(16, 210, s, c, BS_BG, 0);
}

static void bs_status_hex(const char *s, uint32_t v, uint16_t c) {   /* "text 0x12345678" */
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

static void bs_countdown(uint32_t left_ms) {                       /* "AUTOBOOT  NuttX in 1.8 s" */
    char b[64], *p = bs_cat(b, "AUTOBOOT  NuttX in ");
    p = bs_dec(p, left_ms / 1000, 0); *p++ = '.'; p = bs_dec(p, (left_ms / 100) % 10, 0);
    bs_cat(p, " s");
    bs_status_line(b, BS_AMBER);
}

static void bs_footer(const char *s) {
    bs_fill(0, 254, W, H, BS_BG);
    bs_text(16, 255, s, BS_DIM, BS_BG, 0);
}

#define BS_FOOTER_MON  "USB 1209:0002   host: tools/nuvimon.py run nuttx.bin"
#define BS_FOOTER_WAIT "hold the power key = stay in the monitor   USB 1209:0002"

static void bs_monitor(const char *why, uint16_t c) {
    bs_status_line(why, c);
    bs_bar(1, 1, c);
    bs_footer(BS_FOOTER_MON);
}

/* unexpected exception: red band with the name, pc and fault address */
static void bs_fatal(unsigned type, uint32_t pc, uint32_t spsr, uint32_t far) {
    static const char *const nm[8] = { "RESET", "UNDEFINED INSTRUCTION", "SWI", "PREFETCH ABORT",
                                       "DATA ABORT", "RESERVED", "IRQ", "FIQ" };
    char b[64], *p;
    bs_fill(0, 196, W, H, BS_ERR);
    bs_text(16, 202, "MONITOR HALTED - EXCEPTION", BS_BG, BS_ERR, 0);
    bs_text(16, 222, nm[type & 7], BS_BG, BS_ERR, 1);
    p = bs_cat(b, "pc ");   p = bs_hex(p, pc, 8);
    p = bs_cat(p, "  spsr "); p = bs_hex(p, spsr, 8);
    p = bs_cat(p, "  far "); bs_hex(p, far, 8);
    bs_text(16, 252, b, BS_BG, BS_ERR, 0);
}
