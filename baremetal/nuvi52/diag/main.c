/* Colour bars + countdown, then power off. Register facts from static RE of boot.bin
   (see docs/nuvi52.md). */
#include <stdint.h>
#define REG(a)      (*(volatile uint32_t *)(a))
#define FB          ((volatile uint16_t *)0x11d40000)   /* layer 0, RGB565 */
#define W 480
#define H 272
#define LCD_L0_ADDR REG(0x80130020)
#define LCD_L0_PITCH REG(0x80130024)
#define TIMER       REG(0x8002a068)                      /* free-running counter */
#define PWR_STAT    REG(0x8002c018)
#define PWR_CTRL    REG(0x8002c07c)
#define COUNTDOWN_TICKS 20000000u                        /* 20 s if 1 MHz (unverified) */

void dcache_clean_all(void);

static const uint16_t bars[8] = {
    0xFFFF, /* white   */ 0xFFE0, /* yellow */ 0x07FF, /* cyan  */ 0x07E0, /* green */
    0xF81F, /* magenta */ 0xF800, /* red    */ 0x001F, /* blue  */ 0x0000, /* black */
};

static void fill(int x0, int y0, int x1, int y1, uint16_t c) {
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            FB[y * W + x] = c;
}

static void power_off(void) {
    while (PWR_STAT & (1u << 6)) { }        /* wait until the power block is idle */
    PWR_CTRL &= ~(1u << 4);                 /* clear power-hold bit */
}

void main(void) {
    LCD_L0_ADDR = 0x11d40000;               /* re-assert what the boot block already set */
    LCD_L0_PITCH = W * 2;
    for (int i = 0; i < 8; i++)
        fill(i * (W / 8), 0, (i + 1) * (W / 8), H - 24, bars[i]);
    fill(0, H - 24, W, H, 0x0000);
    fill(8, H - 18, W - 8, H - 6, 0xFFFF);  /* full countdown bar */
    dcache_clean_all();

    uint32_t t0 = TIMER;
    int last_w = W - 16;
    for (;;) {
        uint32_t el = TIMER - t0;
        if (el >= COUNTDOWN_TICKS) break;
        int w = (int)((uint64_t)(COUNTDOWN_TICKS - el) * (W - 16) / COUNTDOWN_TICKS);
        if (w < last_w) {                   /* shrink bar from the right */
            fill(8 + w, H - 18, 8 + last_w, H - 6, 0x0000);
            last_w = w;
            dcache_clean_all();
        }
    }
    fill(0, 0, W, H, 0x0000);               /* black screen just before power-off */
    dcache_clean_all();
    power_off();
    for (;;) { }                            /* if power-off didn't work, stay black */
}
