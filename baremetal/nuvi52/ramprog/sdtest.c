/* sdtest: first READ-ONLY look at the microSD slot = MSDC host 1 (0x8002f000).
 * Standard SD init sequence on the MediaTek MSDC host (2026-11-22).  Only host 1 is touched; host 0 (0x8002e000 = eMMC) is never written.
 * Command whitelist: CMD0, 2, 3, 7, 8, 9, 13, 17, 55, ACMD41.  No write command
 * (CMD24/25) exists in this program.  Slow clock (SCLKF 0x7f), 1-bit bus.
 * Prints: register dump, card-detect, OCR, CID, CSD, CRC + first bytes of sector 0.
 */
#include "api.h"

#ifndef H_BASE
#define H_BASE    0x8002f000u        /* host 1 */
#define H_GATE    15
#endif
#define H         H_BASE
#define CFG       R32(H + 0x00)
#define STA       R32(H + 0x04)      /* bit0 FIFO full, bit1 FIFO empty, bit14 clear */
#define INT       R32(H + 0x08)      /* read-to-clear */
#define DAT       R32(H + 0x0c)
#define PS        R32(H + 0x10)      /* bit3 = 0 -> card inserted */
#define IOCON     R32(H + 0x14)
#define SDC_CFG   R32(H + 0x20)
#define SDC_CMD   R32(H + 0x24)
#define SDC_ARG   R32(H + 0x28)
#define SDC_STA   R32(H + 0x2c)
#define RESP(n)   R32(H + 0x30 + 4 * (n))
#define CMDSTA    R32(H + 0x40)
#define DATSTA    R32(H + 0x44)
#define R70       R32(H + 0x70)

#define CLK_SET   0x80001340u        /* write 1 = clock on (power up) */
#define CLK_STAT  0x80001300u

static const struct api *A;
static int err_line;

static void out(const char *s) { puts_(A, s); }
static void hex(const char *label, uint32_t v)
{
    char b[64]; int n = 0;
    while (*label) b[n++] = *label++;
    for (int i = 0; i < 8; i++) b[n++] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
    b[n++] = '\n';
    A->print(b, n);
}
static void wait_us(uint32_t us)
{
    uint32_t t = A->timer(), n = us * 914u / 1000u + 2;
    while (A->timer() - t < n) A->poll();
}
#define TMO 914062u                  /* 1 s */

/* Whitelisted command words (SDC_CMD): resp type in 9:7, data 12:11, bit10 = ID timing. */
static int cmd(uint32_t c, uint32_t arg, int acmd)
{
    uint32_t w;
    if (!acmd) {
        switch (c) {
        case 0:  w = 0x000; break;
        case 2:  w = 0x502; break;   /* R2, ID timing */
        case 3:  w = 0x303; break;   /* R6 */
        case 7:  w = 0x387; break;   /* R1b */
        case 8:  w = 0x088; break;   /* R7 */
        case 9:  w = 0x109; break;   /* R2 */
        case 13: w = 0x08d; break;   /* R1 */
        case 17: w = 0x891; break;   /* R1, single block READ */
        case 55: w = 0x0b7; break;   /* R1 */
        default: err_line = __LINE__; return 0;
        }
    } else if (c == 41) {
        w = 0x5a9;                   /* R3, ID timing */
    } else {
        err_line = __LINE__; return 0;
    }

    uint32_t t = A->timer();
    while (SDC_STA & (c == 13 ? 2 : 1)) if (A->timer() - t > TMO) { err_line = __LINE__; return 0; }
    (void)CMDSTA; (void)DATSTA; (void)INT;
    STA |= 0x4000;
    SDC_ARG = arg;
    SDC_CMD = w;
    t = A->timer();
    for (;;) {
        uint32_t s = CMDSTA;
        if (s & 1) break;
        if (s & 6) { err_line = __LINE__; return 0; }
        if (A->timer() - t > TMO) { err_line = __LINE__; return 0; }
    }
    if (c == 7) {                    /* R1b: wait for busy end (INT bit 6) */
        t = A->timer();
        while (!(INT & 0x40)) if (A->timer() - t > TMO) break;
    }
    return 1;
}

static void set_clock(uint32_t sclkf)
{
    SDC_CFG &= ~(1u << 16);
    CFG = (CFG & ~0xff00u) | (sclkf << 8);
    IOCON = (IOCON & 0x00ffffffu) | ((sclkf ? 2 * sclkf : 1) << 24);
    CFG |= 1u << 6;
    R70 &= ~0x7eu;
    SDC_CFG |= 1u << 16;
    wait_us(20);
}

static uint32_t crc32(const uint8_t *p, int n)
{
    uint32_t c = 0xffffffffu;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1))); }
    return ~c;
}

static int read_sector(uint32_t arg, uint32_t *buf)
{
    SDC_CFG = (SDC_CFG & ~0xfffu) | 512;
    uint32_t t = A->timer();
    while (SDC_STA & 6) if (A->timer() - t > TMO) { err_line = __LINE__; return 0; }
    CFG = (CFG & 0x0fffffffu) | 0x10000000u;          /* PIO */
    STA |= 0x4000;
    if (!cmd(17, arg, 0)) return 0;
    if (RESP(0) & 0x62d80000u) { err_line = __LINE__; return 0; }
    t = A->timer();
    for (int i = 0; i < 128; ) {
        if (!(STA & 2)) { buf[i++] = DAT; continue; }
        if (A->timer() - t > TMO) { err_line = __LINE__; return 0; }
    }
    t = A->timer();
    for (;;) {
        uint32_t s = DATSTA;
        if (s & 1) break;
        if (s & ~1u) { err_line = __LINE__; return 0; }
        if (A->timer() - t > TMO) { err_line = __LINE__; return 0; }
    }
    return 1;
}

static void fail(const char *what)
{
    char b[48]; int n = 0;
    out(what);
    const char *l = " failed, line ";
    while (*l) b[n++] = *l++;
    n += fmt_u32(b + n, (uint32_t)err_line);
    b[n++] = '\n';
    A->print(b, n);
}

__attribute__((section(".text.entry"))) uint32_t prog_main(const struct api *a)
{
    static uint32_t sec[128];
    A = a;

    out("sdtest: host 1 registers as found:\n");
    hex("  clkgate 0x80001300 = ", R32(CLK_STAT));
    hex("  0x80001010 = ", R32(0x80001010));
    hex("  0x80001020 = ", R32(0x80001020));
    for (uint32_t o = 0; o <= 0x70; o += 4) {
        char l[24] = "  +0x..  = ";
        l[5] = "0123456789abcdef"[o >> 4]; l[6] = "0123456789abcdef"[o & 15];
        if (o == 0x08 || o == 0x0c) continue;          /* INT read-to-clear, DAT = FIFO */
        hex(l, R32(H + o));
    }

    if (R32(CLK_STAT) & (1u << H_GATE)) {
        out("sdtest: host 1 clock gated -> ungating\n");
        R32(CLK_SET) = 1u << H_GATE;
        wait_us(10);
    }

    /* host init (host 1 only) */
    CFG |= 8; wait_us(5); CFG &= ~8u;
    CFG = 0x15400061;
    IOCON = ((IOCON & 0xfff87cffu) + 0x100) & ~0xc0u;
    PS = (PS & ~0xf000u) | 7;
    (void)INT;
    wait_us(2000);

    uint32_t ps = PS;
    hex("sdtest: PS after init = ", ps);
    if ((ps & 8) && H_BASE == 0x8002f000u) { out("sdtest: no card detected (PS bit3 = 1)\n"); return 1; }
    out("sdtest: card detected\n");

    hex("sdtest: 0x80001700 = ", R32(0x80001700));
    hex("sdtest: 0x80002600 = ", R32(0x80002600));
    hex("sdtest: 0x80002610 = ", R32(0x80002610));
    hex("sdtest: 0x80060000 = ", R32(0x80060000));
    set_clock(49);
    hex("sdtest: CFG = ", CFG);
    hex("sdtest: IOCON = ", IOCON);
    hex("sdtest: SDC_CFG = ", SDC_CFG);
    SDC_CFG = (SDC_CFG & 0x00ffffffu) | 0x02f00000u;
    wait_us(50000);

    if (!cmd(0, 0, 0)) { fail("CMD0"); return 2; }
    int v2 = cmd(8, 0x1aa, 0) && (RESP(0) & 0xfff) == 0x1aa;
    hex("sdtest: CMD8 R7 = ", v2 ? RESP(0) : 0);
    hex("sdtest: CMDSTA after CMD8 = ", CMDSTA);
    if (!v2) { wait_us(20); cmd(0, 0, 0); wait_us(20); }

    uint32_t ocr = 0, t = a->timer();
    do {
        if (!cmd(55, 0, 0)) { hex("sdtest: CMDSTA = ", CMDSTA); fail("CMD55"); return 3; }
        if (!cmd(41, v2 ? 0x40100000u : 0x00100000u, 1)) { hex("sdtest: CMDSTA = ", CMDSTA); fail("ACMD41"); return 3; }
        ocr = RESP(0);
        if (a->timer() - t > TMO) { hex("sdtest: ACMD41 timeout, OCR = ", ocr); return 3; }
    } while (!(ocr & 0x80000000u));
    hex("sdtest: OCR = ", ocr);
    int hc = (ocr >> 30) & 1;

    if (!cmd(2, 0, 0)) { fail("CMD2"); return 4; }
    hex("sdtest: CID0 = ", RESP(0)); hex("sdtest: CID1 = ", RESP(1));
    hex("sdtest: CID2 = ", RESP(2)); hex("sdtest: CID3 = ", RESP(3));
    if (!cmd(3, 0, 0)) { fail("CMD3"); return 5; }
    uint32_t rca = RESP(0) >> 16;
    hex("sdtest: RCA = ", rca);
    if (!cmd(9, rca << 16, 0)) { fail("CMD9"); return 6; }
    hex("sdtest: CSD0 = ", RESP(0)); hex("sdtest: CSD1 = ", RESP(1));
    hex("sdtest: CSD2 = ", RESP(2)); hex("sdtest: CSD3 = ", RESP(3));
    if (!cmd(7, rca << 16, 0)) { fail("CMD7"); return 7; }
    if (!cmd(13, rca << 16, 0)) { fail("CMD13"); return 8; }
    hex("sdtest: status = ", RESP(0));

    set_clock(4);
    IOCON = (IOCON & 0x00ffffffu) | (8u << 24);
    SDC_CFG |= 0xff000000u;
    if (!read_sector(0, sec)) { fail("read sector 0"); return 9; }
    hex("sdtest: sector 0 crc32 = ", crc32((const uint8_t *)sec, 512));
    hex("sdtest: sector 0 [0]   = ", sec[0]);
    hex("sdtest: sector 0 [1fc] = ", sec[127]);         /* ends in 55aa if MBR/boot */
    out(hc ? "sdtest: SDHC/SDXC card\n" : "sdtest: SDSC card\n");
    out("sdtest: done (nothing written)\n");
    return 0;
}
