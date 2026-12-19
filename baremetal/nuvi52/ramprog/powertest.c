/* powertest: battery / power key / RTC, from GarminOS (static RE 2026-11-22).
 *  - RTC 0x8002c000: keys a3 57 67 d2 @+4..+0x10, 0x5a @+0x14; time fields
 *    year-2000 +0x1c, month +0x20, day +0x24, hour +0x2c, min +0x30, sec +0x34;
 *    +0x18 bit6 busy.  READ ONLY here.
 *  - PMU status 0x80061420: bit0 = power key (0 = pressed), bit3 = ext power.
 *  - Battery ADC: GPIO 53 low, 0x80034000/4/8 = 0, set bit ch in 0x80034004,
 *    wait 0x8003400c bit0 clear, raw = 0x80034010 + 4ch (10 bit), GPIO 53 high.
 *    mV = (2800 raw + 512) / 1023; ch6/ch7 x2 (battery / sense), ch8 x5, ch0 x1.
 * Nothing is written to the RTC, PMU or charger.  RAM only.
 */
#include "api.h"

#define RTC(o)   R32(0x8002c000u + (o))
#define PSTAT    R32(0x80061420u)
#define PSTAT2   R32(0x80061428u)
#define ADC(o)   R32(0x80034000u + (o))
#define DOUT1    R32(0x80002310u)
#define G53      (1u << 21)

static const struct api *A;

static void put(const char *s) { puts_(A, s); }
static void num(const char *label, uint32_t v, const char *tail)
{
    char b[64]; int n = 0;
    while (*label) b[n++] = *label++;
    n += fmt_u32(b + n, v);
    while (*tail) b[n++] = *tail++;
    A->print(b, n);
}
static void hex(const char *label, uint32_t v)
{
    char b[64]; int n = 0;
    while (*label) b[n++] = *label++;
    for (int i = 0; i < 8; i++) b[n++] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
    b[n++] = '\n';
    A->print(b, n);
}
static void wait_ms(uint32_t ms)
{
    uint32_t t = A->timer(), n = ms * 914u + 1;
    while (A->timer() - t < n) A->poll();
}

static void rtc_show(void)
{
    uint32_t t = A->timer();
    while (RTC(0x18) & 0x40) if (A->timer() - t > 914062u) { put("rtc: busy timeout\n"); return; }
    uint32_t y = RTC(0x1c) & 0x7f, mo = RTC(0x20) & 0xf, d = RTC(0x24) & 0x1f;
    uint32_t h = RTC(0x2c) & 0x1f, mi = RTC(0x30) & 0x3f, s = RTC(0x34) & 0x3f;
    char b[48]; int n = 0;
    const char *l = "rtc: 20";
    while (*l) b[n++] = *l++;
    uint32_t f[6] = { y, mo, d, h, mi, s };
    const char sep[6] = { '-', '-', ' ', ':', ':', '\n' };
    for (int i = 0; i < 6; i++) { b[n++] = '0' + f[i] / 10 % 10; b[n++] = '0' + f[i] % 10; b[n++] = sep[i]; }
    A->print(b, n);
}

static uint32_t adc_raw(int ch)
{
    uint32_t t, v;
    DOUT1 &= ~G53;
    t = A->timer(); while (A->timer() - t < 0x33) ;
    ADC(0x00) = 0; ADC(0x04) = 0; ADC(0x08) = 0;
    ADC(0x04) = 1u << ch;
    t = A->timer();
    while (ADC(0x0c) & 1) if (A->timer() - t > 91406u) break;
    v = ADC(0x10 + 4 * ch) & 0x3ff;
    DOUT1 |= G53;
    return v;
}

__attribute__((section(".text.entry"))) uint32_t prog_main(const struct api *a)
{
    A = a;

    put("== RTC ==\n");
    for (uint32_t o = 0; o <= 0x7c; o += 4) {
        char l[16] = "rtc +0x..  ";
        l[7] = "0123456789abcdef"[o >> 4]; l[8] = "0123456789abcdef"[o & 15];
        hex(l, RTC(o));
    }
    rtc_show();
    wait_ms(2000);
    rtc_show();

    put("== power / battery ==\n");
    hex("pstat 0x80061420 = ", PSTAT);
    hex("pstat 0x80061428 = ", PSTAT2);
    put((PSTAT & 8) ? "external power: yes\n" : "external power: no\n");
    hex("gpio dout1 before adc = ", DOUT1);
    static const struct { int ch, mul; const char *name; } chs[] = {
        { 6, 2, "battery (ch6)" }, { 7, 2, "sense (ch7)  " }, { 8, 5, "charger (ch8)" }, { 0, 1, "ch0 (ntc?)   " },
    };
    for (int i = 0; i < 4; i++) {
        uint32_t r = adc_raw(chs[i].ch);
        uint32_t mv = (2800u * r + 512) / 1023 * chs[i].mul;
        char l[48]; int n = 0;
        const char *s = chs[i].name;
        while (*s) l[n++] = *s++;
        l[n++] = ' '; l[n++] = 'r'; l[n++] = 'a'; l[n++] = 'w'; l[n++] = ' ';
        l[n] = 0;
        num(l, r, "  ");
        num("= ", mv, " mV\n");
    }
    hex("gpio dout1 after adc  = ", DOUT1);

    put("== power key: press it briefly now (8 s) ==\n");
    uint32_t last = PSTAT & 1, t0 = a->timer();
    while (a->timer() - t0 < 8u * 914062u) {
        uint32_t k = PSTAT & 1;
        if (k != last) {
            num(k ? "key RELEASED at " : "key PRESSED at ", (a->timer() - t0) / 914u, " ms\n");
            last = k;
        }
        a->poll();
    }
    put("powertest: done (nothing written to RTC/PMU)\n");
    return 0;
}
