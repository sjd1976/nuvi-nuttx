/* bltest: find which PWM channel dims the backlight.  PWM block 0x8002b000
 * ch0 @0x8002b010 = 100 Hz,
 * ch1 @0x8002b050 = 100 kHz, both in pattern mode with 64-bit patterns at
 * +0x20/+0x24; duty = number of one bits.  Only the pattern words are
 * changed (2.5 s per step), and the saved values are restored at the end.
 * Screen: a white screen with a row of boxes; the current step's box is
 * yellow.  Steps 1-4 = ch0 at 4/16/64/0 of 64 bits, steps 5-7 = ch1 at
 * 8/64/0 of 64.  RAM only; nothing touches the eMMC.
 */
#include "api.h"

#define FB   ((volatile uint16_t *)0x11d40000)
#define CH0  0x8002b030
#define CH1  0x8002b070

static void box(int i, uint16_t c)
{
    int x0 = 20 + i * 64, y0 = 100;
    for (int y = y0; y < y0 + 70; y++)
        for (int x = x0; x < x0 + 50; x++) FB[y * 480 + x] = c;
}

static void wait(const struct api *a, uint32_t ms)
{
    uint32_t t0 = a->timer(), n = ms * 914u;
    while (a->timer() - t0 < n) a->poll();
}

static void setbits(uint32_t reg, int k)
{
    R32(reg)     = k >= 32 ? 0xffffffffu : (1u << k) - 1;
    R32(reg + 4) = k >= 64 ? 0xffffffffu : k > 32 ? (1u << (k - 32)) - 1 : 0;
}

static void line(const struct api *a, const char *l, uint32_t step, uint32_t reg)
{
    char b[80]; int n = 0;
    while (*l) b[n++] = *l++;
    n += fmt_u32(b + n, step); b[n++] = ' ';
    for (int w = 0; w < 2; w++) {
        uint32_t v = R32(reg + 4 * w);
        for (int i = 0; i < 8; i++) b[n++] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
        b[n++] = ' ';
    }
    b[n++] = '\n';
    a->print(b, n);
}

static const struct { uint32_t reg; int k; } steps[] = {
    { CH0, 4 }, { CH0, 16 }, { CH0, 64 }, { CH0, 0 },
    { CH1, 8 }, { CH1, 64 }, { CH1, 0 },
};
#define N (sizeof(steps) / sizeof(steps[0]))

__attribute__((section(".text.entry"))) uint32_t prog_main(const struct api *a)
{
    uint32_t s0a = R32(CH0), s0b = R32(CH0 + 4), s1a = R32(CH1), s1b = R32(CH1 + 4);

    for (int i = 0; i < 272 * 480; i++) FB[i] = 0xffff;
    for (unsigned i = 0; i < N; i++) box(i, 0x8410);
    line(a, "bltest: saved ch0 ", 0, CH0);
    line(a, "bltest: saved ch1 ", 1, CH1);
    puts_(a, "bltest: starting in 3 s\n");
    wait(a, 3000);
    for (unsigned i = 0; i < N; i++) {
        box(i, 0xffe0);
        setbits(steps[i].reg, steps[i].k);
        line(a, "bltest: step ", i + 1, steps[i].reg);
        wait(a, 2500);
        R32(CH0) = s0a; R32(CH0 + 4) = s0b; R32(CH1) = s1a; R32(CH1 + 4) = s1b;
        box(i, 0x07e0);
        wait(a, 1000);
    }
    line(a, "bltest: restored ch0 ", 0, CH0);
    line(a, "bltest: restored ch1 ", 1, CH1);
    puts_(a, "bltest: done\n");
    return 0;
}
