/* nüvi 52 bare-metal USB debug channel (polled Mentor MUSB device, full speed).
   USB power-up sequence worked out by observing the stock boot loader's register accesses; see docs/nuvi52.md.
   Enumerates as 1209:0001 (pid.codes test ID), vendor class, bulk IN 0x81 + bulk OUT 0x01.
   v13 = v12 + the factory loader entry (slot52.h, stock52.h).
   v12 = v11 + the 1390's boot screen and menu (common/bootscr480.h, bootflow.h): NuttX, the original firmware from
         its slot (slot52.h), or this monitor.
   v11 = v10 + text boot screen (bootscr.c, font.h from tools/mkfont.py) instead of the debug squares.
   v10 = v9 + AUTOBOOT of a NuttX payload bundled behind the monitor (see autoboot_wait).
   v9 = v8 + RAM LOADER: 'W' write RAM, 'C' crc32, 'X' execute — all limited to RAM window
        0x10800000..0x117fffff. Programs get an API table (print/ticks/timer/poll) in r0.
   v8 = v7 + IRQ handler captures ALL MUSB flags (INTRUSB, INTRTX, INTRRX are read-to-clear; this MUSB
        asserts IRQ 8 for EP events even with INTRTXE=0); main loop uses the captured copies.
   v7 = v6 + disable ALL IRQs first; IRQ 39 = timer tick (ack: read 0x8002a004, write back to 0x8002a008)
        handled + counted; IRQ 8 (USB SOF) as before. 'I' reply adds tick count.
   v6 = v5 + IRQ STORM GUARD (>~8000 IRQ/s -> IRQ 8 disabled again, flag 'storm') + on-screen IRQ diagnostics.
   v5 = v4 + correct TCM check: read bank 0's ITCM region (selection was left on bank 1).
   v4 = + INTERRUPTS: own vectors at 0x0 (ITCM, only after a check), MUSB SOF -> IRQ 8 test,
        safe peek/dump (data aborts caught -> status 5), 'I' command = IRQ stats.
   v3 = USB MONITOR (read-only for memory) + 'T' touch sample (writes ONLY 0x8003403c / 0x80034040 bit0).
   v2 = read-only USB MONITOR. Host->device commands on EP1 OUT, replies on EP1 IN:
     cmd  [u8 type][u8 arg][u16 seq][u32 addr][u32 len]       (12 bytes, little-endian)
     'V'  version                         -> 'v' + ASCII
     'P'  peek32 @addr                    -> 'p' [u8 st][u16 seq][u32 addr][u32 value]
     'D'  dump len bytes @addr, arg=width -> 'd' [u8 st][u16 seq][u32 addr][56 data] ...
     'I'  irq stats -> 'i' [st][seq][itcm][dtcm][vec_ok][irqs][sof][spurious][other][last][cirq50][cirq54]
     'W'  write len (<=52) bytes @addr     -> 'w' [st][seq][u32 addr]          (data = cmd bytes 12..)
     'C'  crc32 of len bytes @addr        -> 'c' [st][seq][u32 addr][u32 crc]
     'X'  call addr(api)                  -> 'x' [st=0][seq] "started", then 'x' [st=0x80][seq][u32 ret] when it returns
          (W/C/X refuse anything outside the RAM window -> st 6)
     'T'  touch sample (4 channels)       -> 't' [u8 st][u16 seq][u32 tsctl][u16 x,y,z1,z2][u8 timeouts][3 pad]
          [u32 0x80061420][u32 0x80061428]   (timeouts bit i = channel i (x,y,z1,z2) timed out)
   plus 'h' heartbeat every ~2 s: 'h' 0 [u16 n][u32 timer].
   st: 0 ok, 1 refused (MUSB window), 2 bad alignment/width, 3 bad length, 5 data abort (unmapped), 6 outside RAM window.
   NO write command. Reading an unmapped address will crash (no abort handler yet).
   Screen status squares (left to right, green = reached):
     0 power-up done  1 bus reset seen  2 SETUP received  3 address set  4 configured  5 data sent
   Square 7 shows the last unhandled SETUP request (red) - for debugging. */
#include <stdint.h>
#define R32(a)  (*(volatile uint32_t *)(a))
#define R16(a)  (*(volatile uint16_t *)(a))
#define R8(a)   (*(volatile uint8_t  *)(a))

/* ---- board ---- */
#define FB      ((volatile uint16_t *)0x11d40000)
#define W 480
#define H 272
#define TIMER   R32(0x8002a068)                 /* ~920 kHz free-running */
static void delay_ticks(uint32_t n) { uint32_t t = TIMER; while ((TIMER - t) < n) { } }

/* ---- MUSB core @0x80100000 ---- */
#define U       0x80100000u
#define FADDR   R8 (U + 0x00)
#define POWER   R8 (U + 0x01)
#define INTRTX  R16(U + 0x02)
#define INTRRX  R16(U + 0x04)
#define INTRTXE R16(U + 0x06)
#define INTRRXE R16(U + 0x08)
#define INTRUSB R8 (U + 0x0a)
#define INTRUSBE R8(U + 0x0b)
#define INDEX   R8 (U + 0x0e)
#define TXMAXP  R16(U + 0x10)
#define CSR0    R16(U + 0x12)                   /* = TXCSR when INDEX != 0 */
#define TXCSR   R16(U + 0x12)
#define COUNT0  R16(U + 0x18)
#define FIFO(n) R8 (U + 0x20 + 4 * (n))
#define TXFIFOSZ  R8 (U + 0x62)
#define TXFIFOADD R16(U + 0x64)
#define RXFIFOSZ  R8 (U + 0x63)
#define RXFIFOADD R16(U + 0x66)
#define RXMAXP  R16(U + 0x14)
#define RXCSR   R16(U + 0x16)
#define RXCOUNT R16(U + 0x18)
#define RXCSR_RXPKTRDY 0x0001
#define RXCSR_FLUSHFIFO 0x0010
#define RXCSR_CLRDATATOG 0x0080

/* CSR0 bits (peripheral mode) */
#define CSR0_RXPKTRDY   0x01
#define CSR0_TXPKTRDY   0x02
#define CSR0_SENTSTALL  0x04
#define CSR0_DATAEND    0x08
#define CSR0_SETUPEND   0x10
#define CSR0_SENDSTALL  0x20
#define CSR0_SVDRXPKTRDY 0x40
#define CSR0_SVDSETUPEND 0x80
/* TXCSR bits */
#define TXCSR_TXPKTRDY  0x0001
#define TXCSR_FLUSHFIFO 0x0008
#define TXCSR_CLRDATATOG 0x0040
#define TXCSR_MODE      0x2000

/* ---- boot screen (v11) ---- */
#define DB_NO_TOUCH_MAP                                    /* own calibration: pen_poll */
#include "../../common/dualboot.h"
#include "bootscr.c"
#define GREEN 0x07E0
#define RED   0xF800
#define GREY  0x4208
#define BLUE  0x001F
/* Old status-square calls -> boot screen: 0..5 = USB pills, 6 = vectors (shown in the
   info rows), 7 = IRQ activity / unsupported SETUP -> small dot in the title band. */
static int menu_up; static uint32_t pills;
static void status(int i, uint16_t c) {
    if (i <= 5) { if (c != GREY) pills |= 1u << i; if (!menu_up) bs_pill(i, c != GREY); }
    else if (i == 7) bs_dot(c == RED ? BS_ERR : (c == GREEN ? BS_OK : BS_LINE));
}

/* ---- interrupts (v4) ---- */
uint32_t read_itcm_region(uint32_t bank); uint32_t read_dtcm_region(uint32_t bank); uint32_t read_tcm_select(void); void icache_invalidate(void);
void irq_enable_cpu(void); uint32_t irq_save(void); void irq_restore(uint32_t);
extern const uint32_t vec_template[16];
volatile uint32_t g_probing, g_abort_hit;
static volatile uint32_t irq_count, sof_count, spurious, other_irq, last_irq, storm, storm_t0, tick_count, other_n; static volatile uint8_t usb_pending; static volatile uint16_t tx_pending, rx_pending;
static uint32_t vectors_ok, itcm_reg, dtcm_reg, itcm1_reg, tcm_sel;
#define CIRQ_EN_L   R32(0x80022040)                 /* write 1 = enable  IRQ n (0..31) */
#define CIRQ_STA    R32(0x80022078)                 /* bits 5:0 = pending IRQ, bit 8 = none */
#define CIRQ_EOI    R32(0x8002207c)                 /* write IRQ number = acknowledge */
#define CIRQ_DIS_L  R32(0x80022048)                 /* write 1 = disable IRQ n (0..31) */
#define CIRQ_DIS_H  R32(0x8002204c)                 /* write 1 = disable IRQ n (32..63) */
#define CIRQ_EN_H   R32(0x80022044)                 /* write 1 = enable  IRQ n (32..63) */
#define GPT_STA     R32(0x8002a004)                 /* timer IRQ status (bit0) */
#define GPT_ACK     R32(0x8002a008)                 /* write status back = clear */

void fatal(int code) {                              /* unexpected exception: paint + halt */
    bs_fatal(code);
    for (;;) { }
}
static void irq_diag(void) {                        /* v11: IRQ problems shown as text on the footer */
    static uint32_t shown;
    uint32_t f = (other_irq ? 1 : 0) | (spurious ? 2 : 0) | (storm ? 4 : 0);
    if (f == shown) return;
    if (menu_up) return;
    shown = f;
    bs_footer(storm ? "IRQ STORM - interrupts disabled, polled mode" :
              spurious ? "spurious IRQs seen (nuvimon.py irq)" : "unexpected IRQ seen (nuvimon.py irq)");
}
void irq_c(void) {
    uint32_t v = CIRQ_STA;
    if (v & 0x100) { spurious++; }
    else {
        uint32_t n = v & 0x3f;
        if (n == 8) {
            uint8_t u = R8(0x8010000a); usb_pending |= u; if (u & 0x08) sof_count++;
            tx_pending |= R16(0x80100002); rx_pending |= R16(0x80100004);     /* clear + keep EP flags */
        }
        else if (n == 39) { uint32_t st = GPT_STA; GPT_ACK = st; if (st & 1) tick_count++; }   /* write-1-to-clear */
        else { other_irq++; other_n = n; }
        last_irq = n;
        CIRQ_EOI = n;
    }
    irq_count++;
    if ((irq_count & 65535) == 0) {                 /* storm guard: 65536 IRQs in < 0.5 s (> 130k/s) -> off */
        uint32_t t = TIMER;
        if ((t - storm_t0) < 457000) {
            storm = 1;
            CIRQ_DIS_L = 0xffffffffu; CIRQ_DIS_H = 0xffffffffu;   /* everything off */
            R8(0x8010000b) = 0;                     /* MUSB INTRUSBE = 0 */
            __asm__ volatile("mrs r0, spsr\n orr r0, r0, #0x80\n msr spsr_c, r0" ::: "r0");  /* return with I set */
        }
        storm_t0 = t;
        irq_diag();
    }
    if ((irq_count & 1023) == 0) status(7, (irq_count & 1024) ? GREEN : 0x07FF);
}
static int install_vectors(void) {
    tcm_sel = read_tcm_select();
    itcm_reg = read_itcm_region(0); dtcm_reg = read_dtcm_region(0); itcm1_reg = read_itcm_region(1);
    if (!(itcm_reg & 1) || (itcm_reg & 0xfffff000u) != 0) return 0;   /* ITCM must be enabled at 0x0 */
    uintptr_t zero = 0; __asm__ volatile("" : "+r"(zero));   /* opaque: not a null constant */
    volatile uint32_t *z = (volatile uint32_t *)zero;
    uint32_t save = z[15]; z[15] = 0x5aa5c33c;
    int ok = (z[15] == 0x5aa5c33c); z[15] = save;
    if (!ok) return 0;
    for (int i = 0; i < 16; i++) z[i] = vec_template[i];
    for (int i = 0; i < 16; i++) if (z[i] != vec_template[i]) return 0;
    icache_invalidate();
    return 1;
}

/* ---- descriptors ---- */
static const uint8_t dev_desc[18] = {
    18, 1, 0x00, 0x02, 0xff, 0x00, 0x00, 64,        /* USB 2.0, vendor class, EP0 64 */
    0x09, 0x12, 0x01, 0x00,                         /* VID 0x1209, PID 0x0001 */
    0x00, 0x01, 0, 0, 0, 1                          /* bcdDevice 1.00, no strings, 1 config */
};
static const uint8_t cfg_desc[32] = {
    9, 2, 32, 0, 1, 1, 0, 0x80, 50,                 /* config: 1 interface, bus powered 100 mA */
    9, 4, 0, 0, 2, 0xff, 0x00, 0x00, 0,             /* interface 0: 2 endpoints, vendor */
    7, 5, 0x81, 0x02, 64, 0, 0,                     /* EP1 IN  bulk, 64 bytes */
    7, 5, 0x01, 0x02, 64, 0, 0                      /* EP1 OUT bulk, 64 bytes */
};

/* ---- USB power-up (replayed from the loader) ---- */
static void usb_powerup(void) {
    R32(0x80003010) = (1u << 0) | 0x37000000; R32(0x80003010) = 0x37000000;  /* reset pulse */
    POWER &= ~0x40;                                  /* soft-disconnect */
    R32(0x80001204) &= ~0x80u;                       /* USB clock on */
    R32(0x8006002c) &= ~0x8000u;                     /* USB clock gate */
    R32(0x80060060) = (R32(0x80060060) & ~0xfu) | 0xa; /* USB clock divider */
    delay_ticks(0x33);
    R32(0x80001340) |= 1u << 1;                      /* USB block enable */
    R32(0x80061358) |= 1;
    delay_ticks(0x1f5);
    R32(0x80100600) &= ~0x40000u;
    R32(0x80100600) |= 0x80000u;
    R32(0x8010060c) |= 0x100u;
    delay_ticks(0xb);
    R32(0x80100610) &= ~0x40000u;
    /* PHY bits */
    R32(0x80100618) &= ~0x4000000u;
    R32(0x80100618) |= 0x40000u;
    R32(0x80100618) &= ~0x20000u;
    R32(0x80100618) &= ~0x200000u;
    R32(0x80100080) &= ~2u;
    delay_ticks(0x44d);
    R32(0x80100600) |= 0x80u;
    delay_ticks(0x1f5);
}

static void ep1_setup(void) {
    INDEX = 1;
    TXFIFOSZ = 3;                                    /* 2^(3+3) = 64 bytes */
    TXFIFOADD = 0x10;                                /* FIFO RAM offset 0x10*8 = 128 (EP0 uses 0..63) */
    TXMAXP = 64;
    TXCSR = TXCSR_MODE | TXCSR_CLRDATATOG | TXCSR_FLUSHFIFO;
    RXFIFOSZ = 3;                                    /* 64 bytes */
    RXFIFOADD = 0x18;                                /* right after the TX FIFO (0x10..0x17) */
    RXMAXP = 64;
    RXCSR = RXCSR_CLRDATATOG | RXCSR_FLUSHFIFO;
    INDEX = 0;
}

/* ---- EP0 state ---- */
static const uint8_t *tx_ptr; static int tx_left; static int pending_addr = -1; static int configured;

static void ep0_send_chunk(void) {
    int n = tx_left > 64 ? 64 : tx_left;
    for (int i = 0; i < n; i++) FIFO(0) = tx_ptr[i];
    tx_ptr += n; tx_left -= n;
    CSR0 = CSR0_TXPKTRDY | (tx_left == 0 ? CSR0_DATAEND : 0);
}

static void ep0_service(void) {
    INDEX = 0;
    uint16_t csr = CSR0;
    if (csr & CSR0_SENTSTALL) { CSR0 = csr & ~CSR0_SENTSTALL; return; }
    if (csr & CSR0_SETUPEND) { CSR0 = CSR0_SVDSETUPEND; tx_left = 0; }
    if (pending_addr >= 0 && !(csr & CSR0_RXPKTRDY)) {   /* status stage of SET_ADDRESS done */
        FADDR = (uint8_t)pending_addr; pending_addr = -1; status(3, GREEN);
    }
    if (!(csr & CSR0_RXPKTRDY)) {
        if (tx_left > 0 && !(csr & CSR0_TXPKTRDY)) ep0_send_chunk();
        return;
    }
    uint8_t s[8];
    int cnt = COUNT0 & 0x7f;
    for (int i = 0; i < 8; i++) s[i] = (i < cnt) ? FIFO(0) : 0;
    status(2, GREEN);
    uint8_t bmRequestType = s[0], bRequest = s[1];
    uint16_t wValue = s[2] | (s[3] << 8), wLength = s[6] | (s[7] << 8);
    static uint8_t zero2[2] = {0, 0};
    if (bmRequestType == 0x80 && bRequest == 6) {        /* GET_DESCRIPTOR */
        const uint8_t *d = 0; int len = 0;
        if ((wValue >> 8) == 1) { d = dev_desc; len = sizeof dev_desc; }
        else if ((wValue >> 8) == 2) { d = cfg_desc; len = sizeof cfg_desc; }
        if (d) {
            CSR0 = CSR0_SVDRXPKTRDY;
            tx_ptr = d; tx_left = len < wLength ? len : wLength;
            ep0_send_chunk();
            return;
        }
    } else if (bmRequestType == 0x00 && bRequest == 5) { /* SET_ADDRESS */
        pending_addr = wValue & 0x7f;
        CSR0 = CSR0_SVDRXPKTRDY | CSR0_DATAEND;
        return;
    } else if (bmRequestType == 0x00 && bRequest == 9) { /* SET_CONFIGURATION */
        configured = (wValue & 0xff) != 0;
        if (configured) { ep1_setup(); status(4, GREEN); }
        CSR0 = CSR0_SVDRXPKTRDY | CSR0_DATAEND;
        return;
    } else if ((bmRequestType & 0x80) && bRequest == 0) { /* GET_STATUS */
        CSR0 = CSR0_SVDRXPKTRDY;
        tx_ptr = zero2; tx_left = wLength < 2 ? wLength : 2;
        ep0_send_chunk();
        return;
    }
    status(7, RED);                                      /* unsupported -> STALL */
    CSR0 = CSR0_SVDRXPKTRDY | CSR0_SENDSTALL;
}

/* ---- EP1 IN (blocking with timeout) ---- */
static int ep1_send_w(const uint8_t *buf, int n, uint32_t max_wait) {
    uint32_t t = TIMER;
    INDEX = 1;
    while (TXCSR & TXCSR_TXPKTRDY) {                     /* previous packet not yet taken by host */
        if ((TIMER - t) >= max_wait) { INDEX = 0; return 0; }  /* host not reading: give up */
    }
    for (int i = 0; i < n; i++) FIFO(1) = buf[i];
    TXCSR = TXCSR_MODE | TXCSR_TXPKTRDY;
    INDEX = 0;
    return 1;
}
static int ep1_send(const uint8_t *buf, int n) { return ep1_send_w(buf, n, 914000); }  /* replies: wait ~1 s */
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static uint32_t get32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static int refused(uint32_t a, uint32_t len) {          /* MUSB core regs: read-to-clear + FIFOs */
    uint32_t lo = 0x80100000u, hi = 0x80100100u;
    return a < hi && a + len > lo;
}
static uint32_t rd_raw(uint32_t a, int w) __attribute__((noinline));
static uint32_t rd_raw(uint32_t a, int w) {
    if (w == 1) return *(volatile uint8_t *)a;
    if (w == 2) return *(volatile uint16_t *)a;
    return *(volatile uint32_t *)a;
}
static int rd_abort;                                /* set if the last rd() hit a data abort */
static uint32_t rd(uint32_t a, int w) {
    g_abort_hit = 0; g_probing = vectors_ok;
    uint32_t v = rd_raw(a, w);
    g_probing = 0; rd_abort = g_abort_hit;
    return rd_abort ? 0 : v;
}

/* ---- touch: AUXADC channel codes X=5, Y=1, Z1=3, Z2=4 ----
   Omitted on purpose: the loader's PDN set/clear of clock bits 0x14/0x15 around the sample
   (unknown which blocks they gate). Only these writes happen: TS_CMD and the TS_CTL start bit. */
#define TS_CMD  R32(0x8003403c)
#define TS_CTL  R32(0x80034040)                          /* bit0 start/busy, bit1 pen-down */
#define TS_DATA R32(0x80034044)
static int gpio_in(int pin) { return (R32(0x80002400 + (pin >> 5) * 0x10) >> (pin & 31)) & 1; }
static int touch_channel(int ch, uint16_t *out) {
    int pin = (ch == 1 || ch == 3 || ch == 4) ? 0x39 : 0x36;  /* loader: 0x39 for 1/3/4, 0x36 for 5 */
    TS_CMD = (uint32_t)(ch & 7) << 4;
    TS_CTL |= 1;                                         /* start */
    uint32_t t = TIMER;
    while (!gpio_in(pin) && (TIMER - t) <= 0x32) { }      /* loader: GPIO ready or 0x32 ticks */
    delay_ticks(3);                                      /* loader: settle >= 2 ticks */
    t = TIMER;
    while (TS_CTL & 1) { if ((TIMER - t) > 9141) return 0; }   /* busy, ~10 ms timeout */
    *out = (uint16_t)TS_DATA;
    return 1;
}

/* ---- RAM loader (v9) ---- */
#define RAMWIN_LO 0x10800000u
#define RAMWIN_HI 0x11800000u
static int in_ramwin(uint32_t a, uint32_t len) { return a >= RAMWIN_LO && len <= RAMWIN_HI - RAMWIN_LO && a + len <= RAMWIN_HI; }
static uint32_t crc32_buf(const volatile uint8_t *p, uint32_t n) {
    uint32_t c = 0xffffffffu;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1))); }
    return ~c;
}
static void main_poll(void);                                /* one USB service pass (defined below) */
static void api_print(const char *s, int n) {
    uint8_t b[64]; b[0] = 'o'; b[1] = 0; b[2] = 0; b[3] = 0;
    while (n > 0) { int k = n > 60 ? 60 : n; for (int i = 0; i < k; i++) b[4 + i] = s[i]; ep1_send(b, 4 + k); s += k; n -= k; }
}
static uint32_t api_ticks(void) { return tick_count; }
static uint32_t api_timer(void) { return TIMER; }
struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void); uint32_t (*timer)(void); void (*poll)(void); };
static const struct api g_api = { 1, api_print, api_ticks, api_timer, main_poll };
static volatile int in_prog;                                /* nested 'X' guard */
static uint32_t hb_last; static uint16_t hb_n;

static volatile uint32_t n_cmd;                             /* commands from a PC: no autoboot */
static void handle_cmd(const uint8_t *c, int n) {
    uint8_t r[64];
    n_cmd++; uint8_t type = c[0], arg = c[1]; uint16_t seq = c[2] | (c[3] << 8);
    uint32_t addr = n >= 8 ? get32(c + 4) : 0, len = n >= 12 ? get32(c + 8) : 0;
    r[2] = seq; r[3] = seq >> 8;
    if (type == 'V') {
        static const char v[] = "nuvi52 usbmon v13 (ram loader + dual boot + factory loader)";
        r[0] = 'v'; r[1] = 0;
        int k = 0; while (v[k]) { r[4 + k] = v[k]; k++; }
        ep1_send(r, 4 + k);
    } else if (type == 'P') {
        r[0] = 'p'; put32(r + 4, addr);
        if (addr & 3) { r[1] = 2; put32(r + 8, 0); }
        else if (refused(addr, 4)) { r[1] = 1; put32(r + 8, 0); }
        else { uint32_t v = rd(addr, 4); r[1] = rd_abort ? 5 : 0; put32(r + 8, v); }
        ep1_send(r, 12);
    } else if (type == 'D') {
        int w = arg ? arg : 4;
        r[0] = 'd';
        if (!(w == 1 || w == 2 || w == 4) || (addr & (w - 1)) || (len & (w - 1))) { r[1] = 2; put32(r + 4, addr); ep1_send(r, 8); return; }
        if (len == 0 || len > 4096) { r[1] = 3; put32(r + 4, addr); ep1_send(r, 8); return; }
        if (refused(addr, len)) { r[1] = 1; put32(r + 4, addr); ep1_send(r, 8); return; }
        r[1] = 0;
        while (len) {
            int k = len > 56 ? 56 : (int)len;
            put32(r + 4, addr);
            for (int i = 0; i < k; i += w) {
                uint32_t v = rd(addr + i, w);
                if (rd_abort) { r[1] = 5; put32(r + 4, addr + i); ep1_send(r, 8); return; }
                for (int b = 0; b < w; b++) r[8 + i + b] = v >> (8 * b);
            }
            if (!ep1_send(r, 8 + k)) return;
            addr += k; len -= k;
        }
    } else if (type == 'I') {
        uint32_t f[15] = { itcm_reg, dtcm_reg, vectors_ok, irq_count, sof_count, spurious, other_irq, last_irq,
                           R32(0x80022050), R32(0x80022054), itcm1_reg, tcm_sel, storm, tick_count, other_n };
        r[0] = 'i'; r[1] = 0;
        for (int i = 0; i < 15; i++) put32(r + 4 + 4 * i, f[i]);
        ep1_send(r, 64);
    } else if (type == 'W') {
        r[0] = 'w'; put32(r + 4, addr);
        int k = n - 12;
        if (k < 0 || (uint32_t)k != len || len > 52) r[1] = 3;
        else if (!in_ramwin(addr, len)) r[1] = 6;
        else { volatile uint8_t *d = (volatile uint8_t *)addr; for (int i = 0; i < k; i++) d[i] = c[12 + i]; r[1] = 0; }
        ep1_send(r, 8);
    } else if (type == 'C') {
        r[0] = 'c'; put32(r + 4, addr);
        if (!in_ramwin(addr, len)) { r[1] = 6; put32(r + 8, 0); }
        else { r[1] = 0; put32(r + 8, crc32_buf((const volatile uint8_t *)addr, len)); }
        ep1_send(r, 12);
    } else if (type == 'X') {
        r[0] = 'x'; put32(r + 4, addr);
        if (!in_ramwin(addr, 4) || in_prog) { r[1] = 6; ep1_send(r, 8); return; }
        r[1] = 0; ep1_send(r, 8);                          /* "started" */
        icache_invalidate();                               /* freshly written code */
        in_prog = 1;
        uint32_t (*f)(const struct api *) = (uint32_t (*)(const struct api *))addr;
        uint32_t ret = f(&g_api);
        in_prog = 0;
        r[1] = 0x80; put32(r + 4, ret); ep1_send(r, 8);    /* "returned" */
    } else if (type == 'T') {
        static const int chans[4] = { 5, 1, 3, 4 };      /* x, y, z1, z2 */
        uint16_t v[4]; uint8_t to = 0;
        put32(r + 4, TS_CTL);                            /* includes pen-down bit before sampling */
        for (int i = 0; i < 4; i++) { if (!touch_channel(chans[i], &v[i])) { v[i] = 0xffff; to |= 1 << i; } }
        for (int i = 0; i < 4; i++) { r[8 + 2 * i] = v[i]; r[9 + 2 * i] = v[i] >> 8; }
        r[16] = to; r[17] = r[18] = r[19] = 0;
        put32(r + 20, R32(0x80061420)); put32(r + 24, R32(0x80061428));
        r[0] = 't'; r[1] = to ? 4 : 0;
        ep1_send(r, 28);
    } else {
        r[0] = '?'; r[1] = 0xff; ep1_send(r, 4);
    }
}

/* ---- autoboot and boot menu ---------------------------------------------
 * The region 0x0e image may carry an OS image (NuttX, linked at 0x10800000) behind the monitor (os_payload.S).
 * Countdown, then it is copied to 0x10800000 and started exactly like 'X' does (r0 = monitor API).  A touch or
 * the power key opens the menu, a PC command keeps the monitor.  NuttX "reboot bootloader" leaves STAY at
 * 0x11ef0000 (survives the watchdog reset) = stay in the monitor once.
 */
extern const uint8_t g_os[], g_os_end[], _start[];
#define STAY_ADDR  0x11ef0000u
#define STAY_MAGIC 0x53544159u                              /* "STAY" */
#define OS_ADDR    0x10800000u
#define TIMER_HZ   914062u
#define KEY_DOWN() ((R32(0x80061420) & 1) == 0)

#include "slot52.h"
#include "emmc52.h"
#include "stock52.h"

#ifdef RAMBUILD
/* Run from the resident monitor (v11 keeps no entry registers): the loader's own copy of the boot arguments, valid
 * as long as nothing was started or staged at 0x10800000 since the reset. */
static uint32_t ram_regs[15];
static const volatile uint32_t *loader_regs(void) { return ram_regs; }
static void loader_regs_init(void)
{ ram_regs[12] = R32(0x10a002f8); ram_regs[11] = R32(0x10a002f4); ram_regs[14] = 0x10000000u; }
#else
extern const volatile uint32_t g_entry_regs[15];
static const volatile uint32_t *loader_regs(void) { return g_entry_regs; }
static void loader_regs_init(void) {}
#endif

#define BF_NOW()                 TIMER
#define BF_MS(t0)                ((uint32_t)((uint64_t)(uint32_t)(TIMER - (t0)) * 1000 / TIMER_HZ))
#define BF_KEY()                 ((int)KEY_DOWN())
#define BF_CMDS()                n_cmd
#define BF_WAIT_2S()             delay_ticks(2 * TIMER_HZ)
#define BF_COLD()                (stock_regs_ok(loader_regs()) && stock_cpu_ok())
#define BF_DEV                   db_dev52
#define BF_CHECK_IMAGE           db_check_image_52
#define BF_CARD_INIT             emmc_init
#define BF_CARD_READ             emmc_read
#define BF_LOADER_OK             BF_COLD
#define BF_START_LOADER          start_loader
static void start_loader(void);
#include "../../common/bootflow.h"

static int have_os(void) { return (uint32_t)(g_os_end - g_os) >= 1024; }

static void draw_home(void) {
    struct bs_info in = { (uint32_t)g_os - (uint32_t)_start, have_os() ? (uint32_t)(g_os_end - g_os) : 0, vectors_ok };
    menu_up = 0;
    bs_frame();
    for (int i = 0; i < 6; i++) bs_pill(i, (pills >> i) & 1);
    bs_info_rows(&in);
}

static void start_os(void) {
    uint32_t n = (uint32_t)(g_os_end - g_os);
    volatile uint32_t *d = (volatile uint32_t *)OS_ADDR;
    const uint32_t *s = (const uint32_t *)g_os;
    bs_status_line("STARTING NuttX ...", BS_OK);
    bs_bar(1, 1, BS_OK);
    for (uint32_t i = 0; i < (n + 3) / 4; i++) d[i] = s[i];
    icache_invalidate();
    in_prog = 1;
    uint32_t (*f)(const struct api *) = (uint32_t (*)(const struct api *))OS_ADDR;
#ifdef RAMBUILD
    struct api *api = (struct api *)0x10700000u;            /* NuttX accepts a table below 0x10800000 only */
    *api = g_api;
#else
    const struct api *api = &g_api;
#endif
    f(api);
    in_prog = 0;                                            /* the OS returned: back to the monitor */
    bs_monitor("MONITOR   NuttX returned", BS_HOST);
}

/* Returns only if the last checks fail. */
static void start_stock(void) {
    struct db_slot s;
    if (ld_state() != STOCK_READY || !BF_COLD() || db_check_header(STAGE_H, &db_dev52, &s) ||
        db_check_image_52(STAGE_I, &db_dev52, &s)) {
        ld_done(DB_BAD_IMAGE); return;
    }
    bs_menu_message("Starting the original firmware ...", BS_OK);
    stock_go(&s, loader_regs());
}

/* Garmin's loader, read from flash; nothing is written.  Returns only if it is not the one we know. */
static void start_loader(void)
{
  uint32_t i, n;
  if (!BF_LOADER_OK()) return;
  bs_menu_message("Starting the factory loader ...", BS_OK);
  ld_done(DB_NO_MAGIC);                            /* the staging area is reused */
  STAGE_H[0] = 0;
  if (BF_CARD_INIT() < 0) return;
  for (i = 0; i < LOADER_SECT; i += n) {
    n = LOADER_SECT - i < LD_SECT ? LOADER_SECT - i : LD_SECT;
    if (BF_CARD_READ(LOADER_FIRST + i, STAGE_I + i * 128, n) < 0) return;
  }
  if (~db_crc_words(0xffffffffu, STAGE_I, LOADER_CLEN / 4) != LOADER_CRC) return;
  loader_go();
}

/* at most every 30 ms: median of 5 readings, pen down before and after; factory-independent calibration of this unit
 * (the launcher's 5-point screen, as in mt3351_touch.c) */
static int touch_axis(int ch, int *out) {
    uint16_t v[5];
    for (int i = 0; i < 5; i++) {
        uint16_t t; int j = i;
        if (!touch_channel(ch, &t)) return 0;
        for (; j > 0 && v[j - 1] > t; j--) v[j] = v[j - 1];
        v[j] = t;
    }
    *out = v[2];
    return v[3] - v[1] <= 20;
}
static int pen_poll(void) {
    static uint32_t last;
    int rx = 0, ry = 0, x = 0, y = 0, pos = 0, down;
    if (TIMER - last < TIMER_HZ / 33) return PEN_NONE;
    last = TIMER;
    down = (TS_CTL & 2) != 0;
    if (down) pos = touch_axis(5, &rx) && touch_axis(1, &ry) && (TS_CTL & 2);
    if (pos) {
        x = (40173 * rx - 78 * ry - 5332323) >> 16; y = (35509 * ry - 139 * rx - 9665888) >> 16;
        x = x < 0 ? 0 : x > W - 1 ? W - 1 : x; y = y < 0 ? 0 : y > H - 1 ? H - 1 : y;
    }
    return db_pen_step(&pen, down, pos, x, y);
}

void main(void) {
    R32(0x80130020) = 0x11d40000; R32(0x80130024) = W * 2;
    loader_regs_init();
    draw_home();

    usb_powerup();
    INTRTXE = 0; INTRRXE = 0; INTRUSBE = 0;
    (void)INTRUSB; (void)INTRTX; (void)INTRRX;
    FADDR = 0;
    POWER = 0x40;                                        /* soft-connect, full speed only */
    status(0, GREEN);

    vectors_ok = install_vectors();                      /* checks ITCM @0x0 first; 0 = IRQs stay off */
    if (vectors_ok) {
        INTRUSBE = 0x08;                                 /* MUSB: start-of-frame -> IRQ line (1 kHz) */
        CIRQ_DIS_L = 0xffffffffu; CIRQ_DIS_H = 0xffffffffu;   /* disable ALL first */
        { uint32_t st = GPT_STA; GPT_ACK = st; }         /* clear any pending timer status */
        storm_t0 = TIMER;
        CIRQ_EN_L = 1u << 8;                             /* enable IRQ 8 (USB SOF) */
        CIRQ_EN_H = 1u << (39 - 32);                     /* enable IRQ 39 (timer tick), now acknowledged properly */
        irq_enable_cpu();
        status(6, BLUE);
    } else {
        status(6, RED);                                  /* ITCM check failed: polled only */
    }

    draw_home();
    if (!vectors_ok) bs_footer("ITCM check failed: interrupts off, polled mode");
    hb_last = TIMER;

    int unasked = 0;                                        /* the monitor was chosen by touch at boot */
    if (!have_os()) bs_monitor("MONITOR   no NuttX payload in this image", BS_DIM);
    else if (R32(STAY_ADDR) == STAY_MAGIC && R32(STAY_ADDR + 4) == ~STAY_MAGIC) {
        R32(STAY_ADDR) = 0; R32(STAY_ADDR + 4) = 0;
        bs_monitor("MONITOR   requested by NuttX (reboot bootloader)", BS_HOST);
    } else { R32(STAY_ADDR) = 0; unasked = boot_ui(0) == ACT_MON_MENU; }

    /* monitor: a tap or the power key opens the menu, unless a PC is working with us */
    uint32_t cmds = n_cmd, busy = TIMER, since = TIMER;
    int key = 1;
    if (unasked) bs_monitor("MONITOR   NuttX starts in 3 min unless a PC connects", BS_HOST);
    for (;;) {
        main_poll();
        if (n_cmd != cmds) { cmds = n_cmd; busy = TIMER; key = 1; unasked = 0; }
        if (unasked && TIMER - since > 180u * TIMER_HZ) { unasked = 0; start_os(); }   /* faulty panel */
        if (TIMER - busy < 5u * TIMER_HZ) continue;
        busy = TIMER - 5u * TIMER_HZ;                       /* stay "idle" across the timer's wrap */
        int k = BF_KEY(), open = pen_poll() == PEN_TAP || (k && !key);
        key = k;
        if (open) { boot_ui(1); cmds = n_cmd; busy = TIMER; key = 1; }
    }
}

/* One pass of the monitor loop; also exported to RAM programs as api->poll(). */
static void main_poll(void) {
    uint32_t cps = irq_save();
    uint8_t usb = INTRUSB | usb_pending; usb_pending = 0;   /* IRQ handler may have consumed flags */
    uint16_t txf = INTRTX | tx_pending; tx_pending = 0;
    uint16_t rxf = INTRRX | rx_pending; rx_pending = 0; (void)rxf;
    if (!storm) irq_restore(cps);                       /* after a storm: IRQs stay off for good */
    if (usb & 0x04) { FADDR = 0; pending_addr = -1; configured = 0; tx_left = 0; status(1, GREEN); }
    if (txf & 1) ep0_service();
    else { INDEX = 0; if (CSR0 & (CSR0_RXPKTRDY | CSR0_SETUPEND | CSR0_SENTSTALL)) ep0_service(); }
    if (!configured) return;
    INDEX = 1;
    if (RXCSR & RXCSR_RXPKTRDY) {                     /* host command */
        uint8_t c[64]; int n = RXCOUNT & 0x7f;
        for (int i = 0; i < n && i < 64; i++) c[i] = FIFO(1);
        RXCSR = RXCSR & ~RXCSR_RXPKTRDY;
        INDEX = 0;
        /* 0xf5 = network packet still in flight from the PC or an ESP32: not a command, must not stop autoboot */
        if (n >= 4 && c[0] != 0xf5) handle_cmd(c, n);
    }
    INDEX = 0;
    if ((TIMER - hb_last) > 1828000) {                   /* heartbeat ~2 s */
        uint8_t h[8]; hb_last = TIMER;
        h[0] = 'h'; h[1] = 0; h[2] = hb_n; h[3] = hb_n >> 8; put32(h + 4, TIMER);
        irq_diag();
        if (ep1_send_w(h, 8, 0)) { hb_n++; status(5, (hb_n & 1) ? GREEN : 0x07FF); }
    }
}
