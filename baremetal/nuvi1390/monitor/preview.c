/* PC preview of the m5 boot screen (as the 52's usbdebug/preview.c):
 *   make -C baremetal/nuvi1390/monitor preview && ./baremetal/nuvi1390/monitor/preview DIR
 * writes DIR/<state>.rgb565 (480x272); tools/rgb565png.py turns them into PNGs. */
#include <stdint.h>
#include <stdio.h>
#define W 480
#define H 272
static uint16_t g_fb[W * H];
#define FB g_fb
#include "bootscr.c"

static void save(const char *dir, const char *name) {
    char p[512]; snprintf(p, sizeof p, "%s/%s.rgb565", dir, name);
    FILE *f = fopen(p, "wb"); if (!f) return; fwrite(g_fb, 2, W * H, f); fclose(f);
}

static void base(int pills, int warm) {
    struct bs_info in = { 0, 1, 1711114, 1580024, 0x01000000u, warm };
    bs_frame();
    for (int i = 0; i < 6; i++) bs_pill(i, i < pills);
    bs_info_rows(&in);
}

int main(int argc, char **argv) {
    const char *d = argc > 1 ? argv[1] : ".";
    base(5, 0); bs_footer(BS_FOOTER_WAIT); bs_countdown(1300); bs_bar(7, 20, BS_AMBER); save(d, "countdown");
    base(5, 0); bs_footer(BS_FOOTER_WAIT); bs_status_line("STARTING NuttX ...", BS_OK); bs_bar(1, 1, BS_OK); save(d, "starting");
    base(6, 0); bs_dot(BS_HOST); bs_monitor("MONITOR   host connected - autoboot cancelled", BS_HOST); save(d, "monitor_host");
    base(5, 0); bs_monitor("MONITOR   power key - autoboot cancelled", BS_ERR); save(d, "monitor_key");
    base(6, 1); bs_monitor("MONITOR   requested by NuttX (reboot)", BS_HOST); save(d, "warm_restart");
    base(6, 1); bs_monitor("MONITOR   requested by NuttX (reboot)", BS_HOST);
    bs_status_line("REBOOT    SP805 watchdog armed", BS_AMBER); save(d, "reboot_R");
    base(6, 0); bs_fatal(4, 0x01023456, 0x6000001f, 0xdeadbeef); save(d, "fatal");
    return 0;
}
