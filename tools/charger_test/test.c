/* Runs the real adc_mv() and chg_update() against a simulated cell. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PKEY 1u
#define CHGCON 2u
#define CHGWDT 3u
#define PSTAT 4u
#define PSTAT2 5u
#define TIMER2 6u
typedef int irqstate_t;
typedef int wdparm_t;
struct wdog_s { int x; };
#define enter_critical_section() 0
#define leave_critical_section(f) ((void)(f))
#define SEC2TICK(s) (s)
#define wd_start(w, d, f, a) ((void)(w))
#define wd_cancel(w) ((void)(w))
#define LOG_WARNING 0
#define LOG_INFO 1
#define syslog(l, ...) ((void)0)
#define nxmutex_lock(m) ((void)0)
#define nxmutex_unlock(m) ((void)0)

static struct { bool ext; int chg, chg_why, chg_s, vbus_mv, ntc_mv, bat_now, chg_ma_now, chg_code, nokick, guard_trips; } g_pwr;
static uint32_t chgcon, pstat, t2;
static uint32_t getreg32(uint32_t a)
{ return a == CHGCON ? chgcon : a == PSTAT ? pstat : a == TIMER2 ? (t2 += 200) : 0; }
static void putreg32(uint32_t v, uint32_t a) { if (a == CHGCON) chgcon = v; }

static double ocv, limit, noise, glitch;        /* cell mV, charger's voltage limit, ADC steps, share of bad samples */
static int force;                               /* next battery samples: this many mV */
static int nforce;
static double rnd(void) { return rand() / (RAND_MAX + 1.0); }
static double amps(void)                        /* mA into the cell, 0.37 ohm */
{
  static const int tab[] = { 50, 88, 150, 225, 300, 450 };
  double i = (limit - ocv) / 0.37;
  int max = tab[(chgcon >> 5) & 0xf];
  return !(chgcon & 2) || i < 0 ? 0 : i > max ? max : i;
}
static uint32_t adc_raw(int ch)
{
  double i = amps(), b = ocv + i * 0.37;
  double mv = ch == 8 ? 5000 / 5. : ch == 0 ? 870 : ch == 7 ? (b + i * 0.2) / 2 : b / 2;
  double v;
  if (ch == 6 && nforce > 0) { nforce--; mv = force / 2.; }
  v = mv * 1023 / 2800 + (rnd() + rnd() - 1) * noise;
  if (rnd() < glitch) v = rnd() * 1023;
  return v < 0 ? 0 : v > 1023 ? 1023 : (uint32_t)(v + .5);
}
#include "adc.inc"
#include "chg.inc"

static int starts, bad;
static void unplug(void) { g_pwr.ext = false; chg_update(); g_pwr.ext = true; }
static void run(int sec)
{
  for (int n = 0; n < sec * 2; n++)
    {
      int before = g_pwr.chg;
      chg_update();
      if (before == CHG_FULL && g_pwr.chg == CHG_CC) starts++;
      ocv += amps() * 0.5 / 3600 * (400. / 600);        /* 600 mAh, about 400 mV from empty to full */
    }
}
static void setup(double mv, double n, double g)
{ srand(1); ocv = mv; limit = 4162; noise = n; glitch = g; nforce = 0; starts = 0; g_pwr.chg_code = CHG_CODE_CC; unplug(); }
static void check(const char *what, bool ok)
{ printf("%-66s %s (%s/%s, %d mV, %d s)\n", what, ok ? "OK  " : "FAIL", g_chg_name[g_pwr.chg], g_chg_why[g_pwr.chg_why], (int)ocv, g_pwr.chg_s); bad += !ok; }

int main(void)
{
  for (int n = 0; n <= 3; n++)
    {
      char s[80];
      setup(3800, n, 0); run(5 * 3600);
      snprintf(s, sizeof(s), "full charge ends in 'full', ADC noise +-%d steps", n);
      check(s, g_pwr.chg == CHG_FULL && !(chgcon & 2) && ocv > 4130);
    }
  int ok = 0;
  for (int k = 0; k < 50; k++)
    { setup(4000, 1.5, 0.0005); srand(k); run(12 * 3600); ok += g_pwr.chg == CHG_FULL && starts == 0; }
  printf("   nights that ended in 'full' without a restart: %d of 50\n", ok);
  check("12 h plugged in, 1 bad sample in 2000", ok == 50);
  setup(4150, 1, 0); run(1200); nforce = 1; force = 1000; run(60);
  check("full: one low sample does not restart charging", g_pwr.chg == CHG_FULL && starts == 0);
  setup(3900, 1, 0); run(60); nforce = 1; force = 5500; run(5);
  check("charging: one high sample is no fault", g_pwr.chg == CHG_CC);
  setup(3900, 1, 0); run(60); nforce = 4; force = 4510; chg_update();
  check("charging: a high reading stops the charger at once", !(chgcon & 2));
  run(5); check("... and it goes on when the next ones are good", g_pwr.chg == CHG_CC && (chgcon & 2));
  setup(3900, 1, 0); run(60); nforce = 100; force = 4300; run(2);
  check("steady over-voltage is a fault within 2 s", g_pwr.chg == CHG_FAULT && !(chgcon & 2));
  setup(4200, 1, 0); limit = 4400; run(10);
  check("charger pushes too high (drops when off): fault within 10 s", g_pwr.chg == CHG_FAULT && !(chgcon & 2));
  run(600); check("fault stays until unplugged", g_pwr.chg == CHG_FAULT);
  unplug(); limit = 4162; ocv = 3900; run(5); check("... then charges again", g_pwr.chg == CHG_CC);
  setup(4150, 1, 0); run(1200); ocv = 3950; run(20);
  check("really below 4.0 V: charges again", g_pwr.chg == CHG_CC && starts == 1);
  setup(3700, 1, 0); pstat = 0x3000; run(1900);
  check("pre-charge gives up after 30 min", g_pwr.chg == CHG_FAULT && g_pwr.chg_why == 5); pstat = 0;
  setup(3600, 1, 0); run(60); for (int i = 0; i < 9 * 3600; i += 60) { ocv = 3600; run(60); }
  check("never full: gives up after 8 h", g_pwr.chg == CHG_FAULT && g_pwr.chg_why == 6);
  printf(bad ? "%d FAILED\n" : "all OK\n", bad);
  return bad != 0;
}
