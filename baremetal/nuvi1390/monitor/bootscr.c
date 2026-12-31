/* Boot screen of the m5 monitor (1390: STA2062 / ARM926EJ-S, 64 MB SDRAM, USB 1209:0002, HWID 972).
 * The look is shared with the 52: common/bootscr480.h.  Included by main.c (device) and preview.c (PC preview),
 * which define FB, W and H first and provide common/dualboot.h.
 */
#define BS_NAME       "NUVI 1390"
#define BS_MONITOR    "BOOT MONITOR m5"
#define BS_CHIP       "STA2062 / ARM926EJ-S"
#define BS_FOOTER_MON "USB 1209:0002   host: tools/nuvimon.py run nuttx.bin"
#include "../../common/bootscr480.h"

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
