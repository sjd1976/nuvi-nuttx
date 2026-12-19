/* PC preview of the boot screen: cc -O2 -o preview preview.c && ./preview DIR
   writes DIR/<state>.rgb565 (480x272); tools/bootscr_preview.py turns them into PNGs. */
#include <stdint.h>
#include <stdio.h>
#define W 480
#define H 272
static uint16_t g_fb[W * H];
#define FB g_fb
#include "bootscr.c"

static void save(const char *dir, const char *name) {
    char p[512]; snprintf(p, sizeof p, "%s/%s.rgb565", dir, name);
    FILE *f = fopen(p, "wb"); fwrite(g_fb, 2, W * H, f); fclose(f);
}

static void base(int pills) {
    struct bs_info in = { 30552, 1367152, 1 };
    bs_frame();
    for (int i = 0; i < 6; i++) bs_pill(i, i < pills);
    bs_info_rows(&in);
    fill(W - 10, 17, W - 4, 23, C_OK);
}

int main(int argc, char **argv) {
    const char *d = argc > 1 ? argv[1] : ".";
    base(1); bs_footer("touch the screen = stay in the monitor    USB 1209:0001");
    bs_countdown(1800); bs_bar(4, 10, C_AMBER); save(d, "countdown");
    base(6); bs_status_line("STARTING NuttX ...", C_OK); bs_bar(1, 1, C_OK);
    bs_footer("touch the screen = stay in the monitor    USB 1209:0001"); save(d, "starting");
    base(6); bs_status_line("MONITOR   touch - autoboot cancelled", C_ERR); bs_bar(1, 1, C_ERR);
    bs_footer("USB 1209:0001   host: tools/nuvimon.py run nuttx.bin"); save(d, "monitor");
    base(1); bs_fatal(4); save(d, "fatal");
    return 0;
}
