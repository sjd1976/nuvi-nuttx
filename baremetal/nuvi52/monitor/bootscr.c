/* Boot screen of the 52's monitor (MT3351 / ARM1136J-S, 32 MB, USB 1209:0001, HWID 1613).  The look is shared with
 * the 1390: common/bootscr480.h.  Included by main.c (device) and preview.c (PC preview), which define FB, W and H
 * first and provide common/dualboot.h.
 */
#define BS_NAME       "NUVI 52"
#define BS_MONITOR    "BOOT MONITOR v13"
#define BS_CHIP       "MT3351 / ARM1136J-S"
#define BS_FOOTER_MON "USB 1209:0001   host: tools/nuvimon.py run nuttx.bin"
#include "../../common/bootscr480.h"

struct bs_info { uint32_t mon_bytes, os_bytes, vectors_ok; };

static void bs_info_rows(const struct bs_info *in) {
    char b[64], *p;
    bs_label_row(0, "CPU");
    bs_text(BS_VAL_X, BS_ROW_Y(0), "ARM1136J-S  468 MHz  MMU off", BS_TEXT, BS_PANEL, 0);
    bs_label_row(1, "MEMORY");
    bs_text(BS_VAL_X, BS_ROW_Y(1), "32 MB DDR at 0x10000000", BS_TEXT, BS_PANEL, 0);
    bs_label_row(2, "VECTORS");
    bs_text(BS_VAL_X, BS_ROW_Y(2), in->vectors_ok ? "ITCM 0x0  IRQ 8 usb  IRQ 39 tick" : "ITCM check FAILED - polled mode",
            in->vectors_ok ? BS_TEXT : BS_ERR, BS_PANEL, 0);
    bs_label_row(3, "SYSTEM");
    p = bs_cat(b, "region 0x0e  HWID 1613  monitor ");
    p = bs_dec(p, in->mon_bytes, 1);
    bs_cat(p, " B");
    bs_text(BS_VAL_X, BS_ROW_Y(3), b, BS_TEXT, BS_PANEL, 0);
    bs_label_row(4, "PAYLOAD");
    if (in->os_bytes) {
        p = bs_cat(b, "NuttX ");
        p = bs_dec(p, in->os_bytes, 1);
        p = bs_cat(p, " B -> 0x");
        bs_hex(p, 0x10800000u, 8);
    } else bs_cat(b, "none (monitor only)");
    bs_text(BS_VAL_X, BS_ROW_Y(4), b, in->os_bytes ? BS_TEXT : BS_DIM, BS_PANEL, 0);
    bs_label_row(5, "USB");
}

static void bs_fatal(int code) {                                    /* unexpected exception */
    static const char *const nm[8] = { "RESET", "UNDEFINED INSTRUCTION", "SWI", "PREFETCH ABORT",
                                       "DATA ABORT", "RESERVED", "IRQ", "FIQ" };
    bs_fill(0, 200, W, H, BS_ERR);
    bs_text(16, 210, "MONITOR HALTED - EXCEPTION", BS_BG, BS_ERR, 0);
    bs_text(16, 232, nm[code & 7], BS_BG, BS_ERR, 1);
}
