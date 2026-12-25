#include <malloc.h>
#include <stdio.h>
#include <time.h>

#include <lvgl/lvgl.h>

#include "nuvi_plugin.h"

static lv_timer_t *g_timer;
static lv_obj_t *g_uptime_lbl;
static lv_obj_t *g_mem_lbl;
static lv_obj_t *g_tap_lbl;
static int g_taps;

static void update_stats(lv_timer_t *t)
{
  struct timespec ts;
  struct mallinfo mi;

  (void)t;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  mi = mallinfo();

  if (g_uptime_lbl != NULL)
    {
      lv_label_set_text_fmt(g_uptime_lbl, "Uptime: %ld s", (long)ts.tv_sec);
    }

  if (g_mem_lbl != NULL)
    {
      lv_label_set_text_fmt(g_mem_lbl, "Free heap: %d KB (largest %d KB)",
                            mi.fordblks / 1024, mi.mxordblk / 1024);
    }
}

static void tap_cb(lv_event_t *e)
{
  (void)e;
  g_taps++;
  if (g_tap_lbl != NULL)
    {
      lv_label_set_text_fmt(g_tap_lbl, "Tapped %d time%s",
                            g_taps, g_taps == 1 ? "" : "s");
    }
}

static void sysinfo_build(lv_obj_t *scr, const struct nuvi_host_api_s *host)
{
  lv_obj_t *title;
  lv_obj_t *btn;
  lv_obj_t *bl;

  (void)host;
  g_taps = 0;

  title = lv_label_create(scr);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(title, lv_color_white(), 0);
  lv_label_set_text(title, LV_SYMBOL_SETTINGS " SysInfo Plugin");
  lv_obj_set_pos(title, 16, 12);

  g_uptime_lbl = lv_label_create(scr);
  lv_obj_set_style_text_font(g_uptime_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(g_uptime_lbl, lv_color_hex(0xd0e4f8), 0);
  lv_obj_set_pos(g_uptime_lbl, 20, 68);

  g_mem_lbl = lv_label_create(scr);
  lv_obj_set_style_text_font(g_mem_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(g_mem_lbl, lv_color_hex(0x90d8a8), 0);
  lv_obj_set_pos(g_mem_lbl, 20, 100);

  btn = lv_button_create(scr);
  lv_obj_set_pos(btn, 20, 152);
  lv_obj_set_size(btn, 200, 56);
  lv_obj_set_style_bg_color(btn, lv_color_hex(0x2a6fb0), 0);
  lv_obj_set_style_radius(btn, 10, 0);
  lv_obj_add_event_cb(btn, tap_cb, LV_EVENT_CLICKED, NULL);
  bl = lv_label_create(btn);
  lv_obj_set_style_text_font(bl, &lv_font_montserrat_16, 0);
  lv_label_set_text(bl, "Tap me!");
  lv_obj_center(bl);

  g_tap_lbl = lv_label_create(scr);
  lv_obj_set_style_text_font(g_tap_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(g_tap_lbl, lv_color_hex(0xffd060), 0);
  lv_obj_set_pos(g_tap_lbl, 240, 170);
  lv_label_set_text(g_tap_lbl, "Tapped 0 times");

  g_timer = lv_timer_create(update_stats, 500, NULL);
  update_stats(g_timer);
}

static void sysinfo_destroy(void)
{
  if (g_timer != NULL)
    {
      lv_timer_delete(g_timer);
      g_timer = NULL;
    }

  g_uptime_lbl = NULL;
  g_mem_lbl = NULL;
  g_tap_lbl = NULL;
}

static const struct nuvi_plugin_info_s g_info =
{
  NUVI_PLUGIN_ABI_VER,
  "SysInfo",
  LV_SYMBOL_SETTINGS,
  0x182430,
  sysinfo_build,
  sysinfo_destroy,
};

NUVI_PLUGIN_EXPORT const struct nuvi_plugin_info_s *nuvi_plugin_info(void)
{
  return &g_info;
}
