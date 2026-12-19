/* msdc.h — READ-ONLY polled eMMC driver for MSDC host 0 (0x8002e000), shared by ramprog programs.
   Replays the loader's read path. mmc_cmd() accepts ONLY CMD13 and CMD17 — there is no write path.
   Requires: "api.h" included first and a global `static const struct api *A;` set before use. */
#define MSDC      0x8002e000u
#define MSDC_CFG  R32(MSDC + 0x00)
#define MSDC_STA  R32(MSDC + 0x04)     /* bit1 = FIFO empty, bit14 = clear (as loader) */
#define MSDC_DAT  R32(MSDC + 0x0c)     /* data FIFO */
#define SDC_CFG   R32(MSDC + 0x20)     /* bits 11:0 block length */
#define SDC_CMD   R32(MSDC + 0x24)
#define SDC_ARG   R32(MSDC + 0x28)
#define SDC_STA   R32(MSDC + 0x2c)     /* bit0 cmd busy, bit1 dat busy */
#define SDC_RESP0 R32(MSDC + 0x30)
#define SDC_CMDSTA R32(MSDC + 0x40)    /* bit0 done, bit1 timeout, bit2 crc */
#define SDC_DATSTA R32(MSDC + 0x44)    /* bit0 done, bit1 timeout, bit2 crc */
#define RCA 1u
#define TMO 2742186u                    /* ~3 s of the 914 kHz counter */

static const struct api *A;
static int err_line;

static int wait_clear(volatile uint32_t *reg, uint32_t mask) {
    uint32_t t = A->timer();
    while (*reg & mask) if (A->timer() - t > TMO) return 0;
    return 1;
}
/* Only CMD13 and CMD17 are possible. Returns 1 on success, response in *resp. */
static int mmc_cmd(uint32_t cmd, uint32_t arg, uint32_t *resp) {
    uint32_t word;
    if (cmd == 13)      word = 13 | (1u << 7);                 /* R1, no data  (= live 0x8d) */
    else if (cmd == 17) word = 17 | (1u << 7) | (1u << 11);    /* R1, single-block data, READ */
    else { err_line = __LINE__; return 0; }                    /* whitelist: refuse everything else */
    if (!wait_clear(&SDC_STA, cmd == 17 ? 3 : 1)) { err_line = __LINE__; return 0; }
    MSDC_STA |= 0x4000;
    SDC_ARG = arg;
    SDC_CMD = word;
    uint32_t t = A->timer();
    for (;;) {
        uint32_t s = SDC_CMDSTA;
        if (s & 6) { err_line = __LINE__; return 0; }          /* timeout / crc */
        if (s & 1) break;
        if (A->timer() - t > TMO) { err_line = __LINE__; return 0; }
    }
    *resp = SDC_RESP0;
    return 1;
}
static int read_block(uint32_t sector, uint32_t *buf) {
    uint32_t r;
    if (!mmc_cmd(13, RCA << 16, &r)) return 0;
    if (((r >> 9) & 0xf) != 4) { err_line = __LINE__; return 0; }   /* must be in 'tran' state */
    SDC_CFG = (SDC_CFG & ~0xfffu) | 512;
    if (!wait_clear(&SDC_STA, 6)) { err_line = __LINE__; return 0; }
    uint32_t cfg = MSDC_CFG;
    MSDC_CFG = (cfg & 0x0fffffffu) | 0x10000000u;               /* PIO mode (loader value) */
    MSDC_STA |= 0x4000;
    int ok = mmc_cmd(17, sector, &r) && (r & 0x62d80000u) == 0;
    if (ok) {
        uint32_t t = A->timer();
        for (int i = 0; i < 128 && ok; ) {
            if (!(MSDC_STA & 2)) { buf[i++] = MSDC_DAT; continue; }
            if (A->timer() - t > TMO) { err_line = __LINE__; ok = 0; }
        }
        t = A->timer();
        while (ok) {
            uint32_t s = SDC_DATSTA;
            if (s & 6) { err_line = __LINE__; ok = 0; break; }
            if (s & 1) break;
            if (A->timer() - t > TMO) { err_line = __LINE__; ok = 0; }
        }
    } else if (!err_line) err_line = __LINE__;
    MSDC_CFG = cfg;                                            /* restore original mode */
    return ok;
}
static uint32_t crc32(const uint8_t *p, int n) {
    uint32_t c = 0xffffffffu;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1))); }
    return ~c;
}
