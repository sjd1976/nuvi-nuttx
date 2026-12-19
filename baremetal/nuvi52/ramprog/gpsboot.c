/* gpsboot: boot the on-chip MT3328 GPS core the way MediaTek's MNL does
 * (protocol: docs/nuvi52_gps.md) and log everything it sends.
 *
 *  1. GPIO 60 reset pulse, UART1 38400 8N1
 *  2. TCXO packet (ack 0x16), wait for the FF2F chip-id packet, reply
 *  3. switch the core to 115200 (ack 0x17), reopen the UART at 115200
 *  4. download the 32 KB DSP image (gps_dsp.bin, extracted locally by tools/extract_blobs.py)
 *  5. post-download setup (baud, 0x16, FF2F sub 5, pad, RF, clock, 0x05)
 *  6. listen for LISTEN_S seconds, then power the core off
 *
 * Every received byte goes to RAM that survives a reset (raw stream at
 * LOG_RX, events at LOG_EV, header at LOG_HDR); read it back with
 * tools/nuvimon.py (dump).  Only the UART and GPIO 60 are touched.  RAM program.
 */
#include "api.h"

#ifndef SRCH_WIN          /* msg 1 [4..5]: Doppler search half-width, Hz (MNL cold default 7092) */
#define SRCH_WIN  7092
#endif
#ifndef LISTEN_S
#define LISTEN_S  40
#endif
#ifndef SC_POST
#define SC_POST 0   /* 183 = ~106 kbaud, needed with the wrong (hard-coded) clock packet */
#endif

#define UA       0x80026000u
#define RBR      R32(UA + 0x00)
#define THR      R32(UA + 0x00)
#define DLL      R32(UA + 0x00)
#define IER      R32(UA + 0x04)
#define DLM      R32(UA + 0x04)
#define FCR      R32(UA + 0x08)
#define LCR      R32(UA + 0x0c)
#define MCR      R32(UA + 0x10)
#define LSR      R32(UA + 0x14)
#define HSPEED   R32(UA + 0x24)
#define DIR1     R32(0x80002010)
#define DOUT1    R32(0x80002310)
#define GPSEN    (1u << 28)                 /* GPIO 60 */

#define LOG_HDR  0x11100000u                /* survives a WDT reset */
#define LOG_EV   0x11101000u                /* 3 x u32 per event, max 1000 */
#define LOG_RX   0x11110000u                /* raw RX bytes, max 4 MB */
#define RX_MAX   0x00400000u
#define EV_MAX   1000u

struct hdr { uint32_t magic, rxn, evn, t0, done; };
#define H ((volatile struct hdr *)LOG_HDR)
#define EV ((volatile uint32_t *)LOG_EV)
#define RXB ((volatile uint8_t *)LOG_RX)

__asm__(".section .rodata\n.balign 4\n.global g_dsp\ng_dsp:\n"
        ".incbin \"gps_dsp.bin\"\n.global g_dsp_end\ng_dsp_end:\n.text\n");
extern const uint8_t g_dsp[], g_dsp_end[];

static const struct api *A;

/* ---- output helpers -------------------------------------------------- */

static void put(const char *s) { puts_(A, s); }
static void hexn(char *b, int *k, uint32_t v, int digits)
{
    for (int i = digits - 1; i >= 0; i--) b[(*k)++] = "0123456789abcdef"[(v >> (4 * i)) & 15];
}
static void say(const char *s, uint32_t v)
{
    char b[96]; int k = 0;
    while (*s && k < 80) b[k++] = *s++;
    hexn(b, &k, v, 8); b[k++] = '\n';
    A->print(b, k);
}

/* ---- event log ---------------------------------------------------------- */

static void ev(uint32_t tag)
{
    uint32_t n = H->evn;
    if (n < EV_MAX) {
        EV[3 * n] = A->timer(); EV[3 * n + 1] = H->rxn; EV[3 * n + 2] = tag;
        H->evn = n + 1;
    }
}

/* ---- UART -------------------------------------------------------------- */

static void uart_baud(int fast)
{
    /* With the 58.5 MHz UART clock:
     * 38400 = HIGHSPEED 2, divisor 381; 115200 = HIGHSPEED 3, divisor 2,
     * sample count 0xfd, sample point 0x7e. */
    while (!(LSR & 0x40)) { }               /* transmitter empty */
    LCR = 0x03; FCR = 0x97;
    LCR = 0xbf; R32(UA + 0x08) &= ~0xc0u;    /* EFR: no auto RTS/CTS */
    LCR = 0x03; MCR = 0;
    if (fast) {
        HSPEED = 3; LCR = 0x83;
        R32(UA + 0x28) = 0xfd; R32(UA + 0x2c) = 0x7e;
        DLL = 2; DLM = 0;
    } else {
        HSPEED = 2; LCR = 0x83;
        DLL = 0x7d; DLM = 0x01;
    }
    LCR = 0x03; IER = 0;
    FCR = 0x07;
}

static void rx_drain(void)
{
    while (LSR & 1) {
        uint8_t c = (uint8_t)RBR;
        uint32_t n = H->rxn;
        if (n < RX_MAX) { RXB[n] = c; H->rxn = n + 1; }
    }
}

static void tx_byte(uint8_t c)
{
    while (!(LSR & 0x20)) rx_drain();
    THR = c;
}

static void wait_ms(uint32_t ms)
{
    uint32_t t = A->timer(), n = ms * 914u + 1;
    while (A->timer() - t < n) rx_drain();
}

/* ---- packets ------------------------------------------------------------ */

static void send_pkt(uint8_t msg, const uint8_t *p, uint32_t n)
{
    uint32_t len = n + 9;
    uint8_t ck = (uint8_t)len ^ (uint8_t)(len >> 8) ^ msg ^ 0xff;

    ev(0x54000000u | ((uint32_t)msg << 16) | n);          /* 'T' msg len */
    tx_byte(0x04); tx_byte(0x24);
    tx_byte((uint8_t)len); tx_byte((uint8_t)(len >> 8));
    tx_byte(msg); tx_byte(0xff);
    for (uint32_t i = 0; i < n; i++) { tx_byte(p[i]); ck ^= p[i]; }
    tx_byte(ck); tx_byte(0x0d); tx_byte(0x0a);
}

/* Parser over the RX log, from 'scan' on.  Returns 1 and fills msg/pl/len
 * for each complete packet. */

static uint32_t g_scan;

static int next_pkt(uint8_t *msg, uint8_t *pl, uint32_t *plen)
{
    for (;;) {
        rx_drain();
        uint32_t n = H->rxn;
        while (g_scan + 1 < n && !(RXB[g_scan] == 0x04 && RXB[g_scan + 1] == 0x24)) g_scan++;
        if (g_scan + 6 > n) return 0;
        uint32_t len = (RXB[g_scan + 2] | (RXB[g_scan + 3] << 8)) & 0x3fff;
        if (len < 9 || len > 4096) { g_scan++; continue; }
        if (g_scan + len > n) return 0;
        *msg = RXB[g_scan + 4];
        *plen = len - 9;
        for (uint32_t i = 0; i < *plen && i < 64; i++) pl[i] = RXB[g_scan + 6 + i];
        g_scan += len;
        return 1;
    }
}

static int g_booted;                        /* payloads scrambled after boot */

static uint8_t unscr(uint8_t c) { return (uint8_t)(((c << 5) | (c >> 3)) ^ 0x59); }

static void show_pkt(uint8_t msg, const uint8_t *pl, uint32_t n)
{
    char b[120]; int k = 0;
    b[k++] = 'r'; b[k++] = 'x'; b[k++] = ' ';
    hexn(b, &k, msg, 2); b[k++] = ' '; b[k++] = 'n'; b[k++] = '=';
    hexn(b, &k, n, 3); b[k++] = ':';
    for (uint32_t i = 0; i < n && i < 24; i++) {
        b[k++] = ' '; hexn(b, &k, g_booted ? unscr(pl[i]) : pl[i], 2);
    }
    b[k++] = '\n';
    A->print(b, k);
}

/* Wait up to ms for an FF1D ack whose first byte is 'code'; -1 = timeout,
 * else the status byte.  If want2f, wait for FF2F with first byte = want2f. */

static int wait_for(int ackcode, int want2f, uint32_t ms)
{
    uint8_t msg, pl[64]; uint32_t n;
    uint32_t t = A->timer(), lim = ms * 914u;

    while (A->timer() - t < lim) {
        while (next_pkt(&msg, pl, &n)) {
            show_pkt(msg, pl, n);
            uint8_t p0 = g_booted ? unscr(pl[0]) : pl[0];
            uint8_t p1 = g_booted ? unscr(pl[1]) : pl[1];
            if (ackcode >= 0 && msg == 0x1d && n >= 2 && p0 == ackcode) return p1;
            if (want2f >= 0 && msg == 0x2f && n >= 1 && p0 == want2f) return 0;
        }
        A->poll();
    }
    return -1;
}

static int step(const char *name, uint8_t msg, const uint8_t *p, uint32_t n,
                int ack, uint32_t ms)
{
    send_pkt(msg, p, n);
    int r = wait_for(ack, -1, ms);
    char b[80]; int k = 0;
    while (*name) b[k++] = *name++;
    if (r < 0) { const char *s = ": NO ACK\n"; while (*s) b[k++] = *s++; }
    else { const char *s = ": ack status "; while (*s) b[k++] = *s++; hexn(b, &k, r, 2); b[k++] = '\n'; }
    A->print(b, k);
    return r;
}

/* ---- main ---------------------------------------------------------------- */

__attribute__((section(".text.entry"))) uint32_t prog_main(const struct api *a)
{
    /* Provenance: these are protocol messages, not tables copied out of any
     * firmware image.  tcxo = message 0x14 with 26 MHz / 57600 (0x1c3) and
     * 26 MHz / 38400 (0x2a5); baud / c16 / c05 = sub-ids of the boot state
     * machine; pad (msg 8 sub 2) and rf (msg 8 sub 1) = the init words the
     * MediaTek driver emits for this board's configuration; clk (msg 8 sub 0)
     * = the computed fractional-N clock setup for the 26 MHz TCXO.  Each was
     * confirmed by the GPS core's ack.  See docs/nuvi52_gps.md.
     */
    static const uint8_t tcxo[]  = { 0x14, 0x00, 0xc3, 0x01, 0xa5, 0x02 };
    static const uint8_t baud[]  = { 0x15, 0x00, 0x00, 0x00 };
    static const uint8_t c16[]   = { 0x16, 0x00, 0x00, 0x00 };
    static const uint8_t pad[]   = { 0x02, 0x00, 0x00, 0x0c, 0x22, 0x11, 0x14, 0x41, 0x14, 0x11, 0x44, 0x11 };
    static const uint8_t rf[]    = { 0x01, 0x00, 0x13, 0x34, 0x78, 0x3e, 0xc3, 0x20, 0x00, 0x00, 0xab, 0xaa,
                                     0xcc, 0xcc, 0xf0, 0xf0, 0xff, 0x00, 0x01, 0x00 };
    /* computed fractional-N branch (config[0x35] = 0xff,
     * f = 26 MHz): N = 1571328000 / f = 60, F = rem * 2^24 / f = 0x6f8988,
     * C = round(f * 5.46e-6) + 2 = 0x90.  NOT the hard-coded 26 MHz words. */
    static const uint8_t clk[]   = { 0x00, 0x00, 0xef, 0x3f, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
                                     0x6f, 0x3c, 0x88, 0x89, 0x90, 0x00, 0xbc, 0x9a, 0xf0, 0xde };
    static const uint8_t c05[]   = { 0x05, 0x00 };
    static const uint8_t r10[]   = { 0x10, 0x00 };
    static const uint8_t r05[]   = { 0x05, 0x00 };
    static const uint8_t query[] = { 0x19, 0x00 };
    uint32_t dsplen = (uint32_t)(g_dsp_end - g_dsp);
    int r;

    A = a;
    H->magic = 0; H->rxn = 0; H->evn = 0; H->done = 0; H->t0 = a->timer();
    H->magic = 0x4c535047;                  /* "GPSL" */
    g_scan = 0; g_booted = 0;

    say("gpsboot: dsp image bytes ", dsplen);
    if (dsplen != 0x7ffc || g_dsp[0] != 0xfa || g_dsp[1] != 0x3f) { put("gpsboot: bad DSP image\n"); return 1; }

    if (R32(0x80001300) & (1u << 6)) { R32(0x80001340) = 1u << 6; wait_ms(1); }
    uart_baud(0);
    DIR1 |= GPSEN;
    DOUT1 &= ~GPSEN; wait_ms(100);
    DOUT1 |= GPSEN;  wait_ms(20);
    ev(0x50000001);                          /* power on */
    put("gpsboot: core powered, 38400\n");

    /* 1. TCXO */
    send_pkt(0x08, query, 2);
    r = wait_for(-1, -1, 100);
    r = step("tcxo", 0x08, tcxo, 6, 0x16, 2000);
    if (r < 0) {
        put("gpsboot: no answer at 38400 - trying reset at 115200\n");
        uart_baud(1);
        static const uint8_t rst[] = { 0x04, 0x00 };
        for (int i = 0; i < 3; i++) { send_pkt(0x05, rst, 2); wait_ms(20); }
        wait_ms(1000);
        uart_baud(0);
        r = step("tcxo (retry)", 0x08, tcxo, 6, 0x16, 2000);
        if (r < 0) goto off;
    }
    step("tcxo 2", 0x08, tcxo, 6, 0x16, 500);

    /* 2. chip id */
    r = wait_for(-1, 0x10, 3000);
    put(r < 0 ? "chip id FF2F/10: not seen (continuing)\n" : "chip id FF2F/10: seen\n");
    send_pkt(0x1d, r10, 2);

    /* 3. 115200 */
    r = step("baud 115200", 0x08, baud, 4, 0x17, 2000);
    wait_ms(50);
    uart_baud(1);
    r = step("baud 115200 (2)", 0x08, baud, 4, 0x17, 2000);
    if (r < 0) goto off;

    /* 4. DSP download */
    r = step("dsp header", 0x0b, g_dsp, 8, 0x1a, 2000);
    if (r < 0) goto off;
    for (uint32_t off = 8; off < dsplen; ) {
        uint32_t n = dsplen - off > 2000 ? 2000 : dsplen - off;
        int last = off + n >= dsplen;
        for (int tries = 0; ; tries++) {
            send_pkt(last ? 0x0d : 0x0c, g_dsp + off, n);
            r = wait_for(0x14, -1, 3000);
            if (r >= 0) break;
            uint8_t msg, pl[64]; uint32_t pn;  /* 0x15 = resend */
            (void)msg; (void)pl; (void)pn;
            if (tries >= 2) { say("dsp chunk failed at ", off); goto off; }
        }
        off += n;
    }
    say("dsp download done, bytes ", dsplen);

    /* 5. post-download setup */
    step("baud again", 0x08, baud, 4, 0x17, 2000);
    step("baud again (2)", 0x08, baud, 4, 0x17, 2000);
    step("cmd 16", 0x08, c16, 4, 0x18, 2000);
    /* acks and FF2F status stay unscrambled after the boot (live 2026-11-23) */
    ev(0x50000002);
    r = wait_for(-1, 0x05, 3000);
    put(r < 0 ? "FF2F/05: not seen (continuing)\n" : "FF2F/05: seen\n");
    send_pkt(0x1d, r05, 2);
    step("pad", 0x08, pad, sizeof(pad), 0x04, 2000);
    step("rf", 0x08, rf, sizeof(rf), 0x01, 2000);
    step("clock", 0x08, clk, sizeof(clk), 0x00, 2000);
    step("cmd 05", 0x08, c05, sizeof(c05), 0x03, 2000);
    ev(0x50000003);

    if (SC_POST) {                              /* experimental: core baud after clock-OK */
        while (!(LSR & 0x40)) { }
        LCR = 0x83; R32(UA + 0x28) = SC_POST; R32(UA + 0x2c) = SC_POST / 2;
        DLL = 3; DLM = 0; LCR = 0x03;
        say("post-cmd05 rx baud 58.5M/(3*(sc+1)), sc=", SC_POST);
    }

    /* 6. clock handshake :
     * wait for FF2F sub 8 "clock OK", answer 1D [08 00].  Earlier runs got
     * this packet with bit errors, so accept up to 3 s and answer anyway. */
    {
        static const uint8_t r08[] = { 0x08, 0x00 };
        uint32_t before = H->rxn;
        r = wait_for(-1, 0x08, 3000);
        say(r < 0 ? "FF2F/08 not parsed; new rx bytes " : "FF2F/08 clock OK seen; new rx bytes ",
            H->rxn - before);
        g_scan = H->rxn;                         /* skip a damaged packet */
        send_pkt(0x1d, r08, 2);
        g_booted = 1;                            /* RX payloads scrambled from now on */
        ev(0x50000004);
        put("gpsboot: clock handshake answered, listening\n");
    }

    /* 7. listen; answer every 0x2c epoch with NEXT, msg 1 (no channels),
     * msg 3 list 0 empty, msg 3 list 1 = PRN 1..32, end marker 0x1c. */
    {
        static uint32_t cnt[64];
        static uint8_t chp[16], chs[16], chq[16];
        for (int i = 0; i < 16; i++) chp[i] = chs[i] = chq[i] = 0;
        for (int i = 0; i < 64; i++) cnt[i] = 0;   /* RAM programs get no BSS clear */
        static uint8_t l1[4 + 64];
        /* msg 1 = search header : [0..1] s16 centre Hz,
         * [4..5] u16 half-width Hz, [6..9] ref tick, [10..11] n msg-2 records.  All
         * zero = a 0 Hz window: the core only searched +-190 Hz (first lock run). */
        static uint8_t m1[16];
        for (int i = 0; i < 16; i++) m1[i] = 0;
        m1[4] = SRCH_WIN & 0xff; m1[5] = SRCH_WIN >> 8; m1[14] = m1[15] = 0xff;
        static const uint8_t l0[4] = { 0, 0, 0, 0 };
        l1[0] = 1; l1[1] = 0; l1[2] = 32; l1[3] = 0;
        for (int p = 1; p <= 32; p++) { l1[2 + 2 * p] = (uint8_t)p; l1[3 + 2 * p] = 0; }

        uint32_t t = a->timer(), last = t, shown = 0, epochs = 0;
        uint8_t msg, pl[64]; uint32_t n;
        int start_resent = 0;
        while (a->timer() - t < LISTEN_S * 914062u) {
            while (next_pkt(&msg, pl, &n)) {
                for (uint32_t q = 0; q < n && q < 64; q++) pl[q] = unscr(pl[q]);
                cnt[msg & 63]++;
                if (msg == 0x29 && n >= 0x1a && pl[0] < 16) {
                    chp[pl[0]] = pl[1]; chs[pl[0]] = pl[2]; chq[pl[0]] = pl[0x18];
                }
                if (shown++ < 60) { g_booted = 0; show_pkt(msg, pl, n); g_booted = 1; }
                if (msg == 0x2f && n >= 1) {      /* status: acknowledge like MNL */
                    uint8_t rep[2] = { pl[0], 0 };
                    send_pkt(0x1d, rep, 2);
                    say("FF2F status, acked: ", pl[0]);
                }
                if (msg == 0x2c && n >= 4) {
                    /* u32 stored high halfword first, halfwords LE */
                    uint32_t tick = ((uint32_t)(pl[0] | pl[1] << 8) << 16) | (pl[2] | pl[3] << 8);
                    uint32_t nx = tick + 1000;
                    uint8_t next[4] = { (uint8_t)(nx >> 16), (uint8_t)(nx >> 24),
                                        (uint8_t)nx, (uint8_t)(nx >> 8) };
                    send_pkt(0x00, next, 4);
                    send_pkt(0x01, m1, 16);
                    send_pkt(0x03, l0, 4);
                    send_pkt(0x03, l1, 4 + 64);
                    send_pkt(0x1c, 0, 0);
                    if (epochs++ < 3) say("epoch tick ", tick);
                }
            }
            if (epochs == 0 && start_resent < 2 &&
                a->timer() - t > (start_resent ? 15u : 5u) * 914062u) {
                static const uint8_t cmd[3][2] = { { 0, 0 }, { 2, 0 }, { 3, 0 } };
                static const uint8_t comd1[2] = { 1, 0 };
                put(start_resent ? "gpsboot: still no epoch - restart with COMD 1\n"
                                 : "gpsboot: no epoch after 5 s - restart sequence\n");
                send_pkt(0x05, start_resent ? comd1 : cmd[0], 2);
                wait_ms(20);
                send_pkt(0x05, cmd[1], 2);
                for (int bb = 0; bb < 3; bb++) { for (int z = 0; z < 100; z++) tx_byte(0); wait_ms(1); }
                send_pkt(0x05, cmd[2], 2);
                start_resent++;
            }
            if (a->timer() - last > 10u * 914062u) {
                last = a->timer();
                char b[200]; int k = 0;
                const char *s = "ids:";
                while (*s) b[k++] = *s++;
                for (int i = 0; i < 64 && k < 180; i++) if (cnt[i]) {
                    b[k++] = ' '; hexn(b, &k, i, 2); b[k++] = '=';
                    hexn(b, &k, cnt[i] > 0xffff ? 0xffff : cnt[i], 4);
                }
                b[k++] = '\n';
                A->print(b, k);
                k = 0;                           /* ch:PRN/state/q */
                b[k++] = 'c'; b[k++] = 'h';
                for (int c = 0; c < 16 && k < 180; c++) if (chp[c]) {
                    b[k++] = ' '; hexn(b, &k, c, 1); b[k++] = ':';
                    hexn(b, &k, chp[c], 2); b[k++] = '/'; hexn(b, &k, chs[c], 2);
                    b[k++] = '/'; hexn(b, &k, chq[c], 2);
                }
                b[k++] = '\n';
                A->print(b, k);
            }
            a->poll();
        }
        say("epochs ", epochs);
    }

off:
    DOUT1 &= ~GPSEN;
    ev(0x50000000);
    H->done = 1;
    say("gpsboot: core off. rx bytes ", H->rxn);
    say("gpsboot: events ", H->evn);
    return 0;
}
