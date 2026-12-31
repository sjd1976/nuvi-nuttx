/* PC preview of the nuvi 200 start menu:  make preview200 && ./preview200 DIR   (DIR/NAME.rgb565, 320x240) */
#include <stdint.h>
#include <stdio.h>
#define W 320
#define H 240
static uint16_t g_fb[W * H];
#define FB g_fb
#include "bootscr200.h"
static void save(const char *d, const char *n) { char p[512]; snprintf(p, sizeof p, "%s/%s.rgb565", d, n); FILE *f = fopen(p, "wb"); if (f) { fwrite(g_fb, 2, W * H, f); fclose(f); } }
int main(int c, char **v)
{
  const char *d = c > 1 ? v[1] : ".";
#define HOME s2_home("BOOT MONITOR d5", 1062046, 3456789, "ready, 1209:0004", BS_OK)
  HOME; s2_prompt(); s2_countdown(3800, 5000); save(d, "1_countdown");
  s2_message("NuttX: reading ...", BS_AMBER); s2_status("", BS_TEXT); s2_bar(60, 100, BS_OK); save(d, "2_loading");
  s2_menu = 1; bs_menu_frame(); bs_menu_entries(DB_OS, 1, 1, "original software", 0, 0); save(d, "3_menu");
  bs_menu_entries(DB_STOCK, 1, 1, "original software", 0, DB_STOCK); save(d, "4_confirm");
  s2_status("Garmin copy damaged (CRC)", BS_ERR); save(d, "5_error");
  HOME; s2_monitor("a PC is connected"); save(d, "6_monitor");
  return 0;
}
