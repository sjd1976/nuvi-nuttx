/* Look of the boot screens: palette, text and number helpers.  Included after FB (uint16_t framebuffer), W and H are
 * defined, or BS_AT(x, y) = the place of a pixel where rows do not follow each other in memory (nuvi 350).  Used by the 52, 1390 and 200.  Freestanding: no libc. */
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

#ifndef BS_READY
#define BS_READY 1                                 /* 0 = no usable screen: draw nothing */
#endif
static void bs_fill(int x0, int y0, int x1, int y1, uint16_t c) {
    if (!BS_READY) return;
#ifdef BS_AT
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) *BS_AT(x, y) = c;
#else
    for (int y = y0; y < y1; y++) { volatile uint16_t *r = FB + y * W; for (int x = x0; x < x1; x++) r[x] = c; }
#endif
}

static uint16_t bs_blend(uint16_t fg, uint16_t bg, unsigned a) {   /* a = 0..15 */
    unsigned r = (((fg >> 11) & 31) * a + ((bg >> 11) & 31) * (15 - a)) / 15;
    unsigned g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * (15 - a)) / 15;
    unsigned b = ((fg & 31) * a + (bg & 31) * (15 - a)) / 15;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

/* Draw a string; big = 12x24 font, else 8x16.  Returns the x after the text. */
static int bs_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int big) {
    if (!BS_READY) return x;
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
#ifdef BS_AT
            for (int xx = 0; xx < cw; xx += 2) {
                uint8_t v = *g++;
                *BS_AT(x + xx, y + yy) = lut[v >> 4];
                *BS_AT(x + xx + 1, y + yy) = lut[v & 15];
            }
#else
            volatile uint16_t *row = FB + (y + yy) * W + x;
            for (int xx = 0; xx < cw; xx += 2) {
                uint8_t v = *g++;
                row[xx] = lut[v >> 4];
                row[xx + 1] = lut[v & 15];
            }
#endif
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
