/* PC preview of the boot screen: cc -O2 -o preview preview.c && ./preview DIR
   writes DIR/<state>.rgb565 (480x272); tools/bootscr_preview.py turns them into PNGs. */
#include <stdint.h>
#include <stdio.h>
#define W 480
#define H 272
static uint16_t g_fb[W * H];
#define FB g_fb
#define DB_NO_TOUCH_MAP
#include "../../common/dualboot.h"
#include "bootscr.c"

static void save(const char *dir, const char *name) {
    char p[512]; snprintf(p, sizeof p, "%s/%s.rgb565", dir, name);
    FILE *f = fopen(p, "wb"); fwrite(g_fb, 2, W * H, f); fclose(f);
}

static void base(int pills) {
    struct bs_info in = { 41000, 1938000, 1 };
    bs_frame();
    for (int i = 0; i < 6; i++) bs_pill(i, i < pills);
    bs_info_rows(&in);
}

int main(int argc, char **argv) {
    const char *d = argc > 1 ? argv[1] : ".";
    base(5); bs_prompt(); bs_countdown(3800); bs_bar(12, 50, BS_AMBER); save(d, "countdown");
    base(5); bs_menu_frame(); bs_menu_entries(DB_OS, 1, 0, "looking for a Garmin copy", 1, 0); save(d, "menu_checking");
    bs_menu_entries(DB_OS, 1, 1, "original software", 1, 0); save(d, "menu_ready");
    bs_menu_entries(DB_OS, 1, 1, "original software", 1, DB_STOCK); save(d, "menu_confirm");
    base(6); bs_dot(BS_OK); bs_monitor("MONITOR   touch the screen for the boot menu", BS_HOST); save(d, "monitor");
    base(1); bs_fatal(4); save(d, "fatal");
    return 0;
}
