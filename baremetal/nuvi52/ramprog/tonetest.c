/* tonetest: play a quiet 1 kHz tone on the speaker for ~1.5 s, then power the
 * audio path down again.  Sequence (2026-11-22):
 *   audio block 0x8004b000 (ring buffer read from RAM by the block itself),
 *   analog 0x80061100 / 0x80061200, clock gates 45/46/51 (0x80001344 / 0x80001324),
 *   speaker amplifier enable = GPIO 47 (bank 1 bit 15), active high.
 * Volume: lowest non-mute digital gain (0x1a), analog gain 0, channel volume
 * 0x400 (1/4 of unity), samples +-3000 of 32767.  RAM only.
 */
#include "api.h"

#define AU        0x8004b000u
#define CH0(o)    R32(AU + (o))
#define GLB       R32(AU + 0x100)
#define GLB104    R32(AU + 0x104)
#define IACK      R32(AU + 0x10c)
#define DACEN     R32(AU + 0x200)
#define DGAIN     R32(AU + 0x204)
#define A208      R32(AU + 0x208)
#define AN110C    R32(0x8006110c)
#define AN1200    R32(0x80061200)
#define AN1204    R32(0x80061204)
#define AN1208    R32(0x80061208)
#define AN120C    R32(0x8006120c)
#define GPIO_DIR1  R32(0x80002010)
#define GPIO_DOUT1 R32(0x80002310)
#define AMP        (1u << 15)        /* GPIO 47 */
#define BUF        0x11dcc400u
#define NS         8192              /* 16-bit mono samples = 16 KB */

static const struct api *A;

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

/* 1 kHz at 16 kHz = 16 samples per period; 8192 samples = 512 periods. */
static const int16_t sine16[16] = {
    0, 1148, 2121, 2772, 3000, 2772, 2121, 1148,
    0, -1148, -2121, -2772, -3000, -2772, -2121, -1148
};

__attribute__((section(".text.entry"))) uint32_t prog_main(const struct api *a)
{
    A = a;
    volatile int16_t *buf = (volatile int16_t *)BUF;

    hex("tone: clkgate 0x80001304 = ", R32(0x80001304));
    hex("tone: gpio dir1 = ", GPIO_DIR1);
    hex("tone: gpio dout1 = ", GPIO_DOUT1);
    hex("tone: an1200 = ", AN1200);
    hex("tone: an1204 = ", AN1204);

    for (int i = 0; i < NS; i++) buf[i] = sine16[i & 15];

    /* power up */
    R32(0x80001344) = 0x86000;                       wait_ms(1);
    hex("tone: clkgate after = ", R32(0x80001304));
    hex("tone: glb before = ", GLB);
    DGAIN = 0x1fc; A208 = 0x59; GLB104 &= ~3u;       wait_ms(1);
    AN120C = 2; AN110C |= 1u << 15; AN1204 |= 0x1000;
    DACEN &= ~1u; AN1208 = 0x13;                     wait_ms(1);
    AN110C &= ~(1u << 15); AN1204 &= ~0x1000u; AN1208 = 0x1f;
    wait_ms(2);
    DGAIN |= 0xc; DACEN |= 1; DGAIN &= ~0xcu;        wait_ms(1);
    DGAIN = (DGAIN & ~(0x3fu << 4)) | (0x1au << 4);
    AN1200 = 0;                                      wait_ms(1);

    /* channel 0: 16 kHz (code 5), mono (bit5), 16-bit (bit6) */
    CH0(0x00) = BUF;
    CH0(0x04) = BUF + NS * 2 - 1;
    CH0(0x10) = 0x65;
    CH0(0x14) = 0x400;
    CH0(0x18) = NS / 4;
    GLB |= 0x11;                                     wait_ms(1);
    GPIO_DIR1 |= AMP;
    GPIO_DOUT1 |= AMP;
    A->print("tone: playing\n", 14);

    uint32_t p0 = CH0(0x08);
    wait_ms(300);
    uint32_t p1 = CH0(0x08);
    hex("tone: read ptr  t0 = ", p0);
    hex("tone: read ptr +0.3s = ", p1);
    wait_ms(1200);

    /* stop + power down */
    GPIO_DOUT1 &= ~AMP;                              wait_ms(1);
    GLB &= ~0x11u; IACK = 1; CH0(0x18) = 0;
    AN120C = 2; AN1208 = 0x13; DACEN &= ~1u;
    AN110C |= 1u << 15; AN1204 |= 0x1000; AN1208 = 0;
    R32(0x80001324) = 0x86000;
    A->print("tone: stopped, powered down\n", 28);
    return 0;
}
