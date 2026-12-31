/* See run.sh.  Time runs only in nxsig_usleep(); one step of the driver's loop takes 20..40 ms, as on the unit. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sim.h"
#include "omap16xx_power.h"

static uint64_t now_us; static double hz; static bool level, ext, was_off; static double press[4];   /* pressed from, to, from, to */ static uint32_t hold_clr;
static int (*thread)(int, char **); static const struct file_operations *fops; static jmp_buf done; static uint64_t until;
static int bad, bat = 4000, tdiff = 116;                         /* 350: mV, and a diode reading of about 25 C */
#define CHECK(c) do { if (!(c)) { bad++; printf("FAILED: %s (line %d): %s", #c, __LINE__, text()); } } while (0)

static bool key_pin(void) { double t = now_us / 1e6; return (t >= press[0] && t < press[1]) || (t >= press[2] && t < press[3]); }
static bool stat_pin(void) { return hz > 0 ? (uint64_t)(now_us * hz * 2 / 1e6) & 1 : level; }
uint32_t getreg32(uint32_t a)
{
  uint32_t v = 0;
  if (a == PWR_G4 + 0x2c) v = stat_pin() ? 1u << 14 : 0;
  if (a == PWR_G2 + 0x2c) v = ext == (UNIT == 350) ? 1u << 11 : 0;
  if (a == (UNIT == 200 ? PWR_G3 : PWR_G1) + 0x2c) v = key_pin() ? 0 : UNIT == 200 ? 1 : 8;
  if (a == PWR_G3 + 0x2c && UNIT == 350) v |= 1u << 7;           /* no gauge answers */
  if (a == PWR_G3 + 0x34 || a == PWR_G2 + 0x34) v = 0xffff;      /* inputs */
  if (a >= 0xfffec500 && a < 0xfffec600) { static uint32_t t = 1u << 30; t -= 1000; v = t; }   /* timer 1 */
  return v;
}
void putreg32(uint32_t v, uint32_t a) { if (a == PWR_G4 + 0xb0 && v == 1u << 8) { hold_clr++; was_off = true; longjmp(done, 1); } }
uint16_t getreg16(uint32_t a) { return a == 0xfffe6034 ? 0 : 1; }
void putreg16(uint16_t v, uint32_t a) { }
clock_t clock_systime_ticks(void) { return now_us / 10000; }
int nxsig_usleep(uint32_t us) { now_us += us + rand() % 20000; if (now_us >= until) longjmp(done, 1); return 0; }
int kthread_create(const char *n, int p, int s, int (*f)(int, char **), char **a) { thread = f; return 1; }
int register_driver(const char *p, const struct file_operations *f, int m, void *x) { fops = f; return 0; }
int enter_critical_section(void) { return 0; }
void leave_critical_section(int f) { }
int up_irq_save(void) { return 0; }
void sync(void) { }
int omap16xx_touch_aux(int ch) { return ch == 0xa4 ? bat / 4 : ch == 0x84 ? 600 : 600 + tdiff; }

static const char *text(void) { static char b[440]; struct file f = { 0 }; ssize_t n = fops->read(&f, b, sizeof b - 1); b[n > 0 ? n : 0] = 0; return b; }
static bool has(const char *s) { char k[64]; snprintf(k, sizeof k, " %s", s); const char *t = text(), *p = strstr(t, k); return p && strchr(" \n", p[strlen(k)]); }
static int put(const char *s) { struct file f = { 0 }; int r = 0; until = UINT64_MAX; if (!setjmp(done)) r = fops->write(&f, s, strlen(s)); return r; }
static void run(double s) { until = now_us + (uint64_t)(s * 1e6); if (!setjmp(done)) thread(0, NULL); }

int main(void)
{
  int mv, pct, e, ma, key; unsigned long p, l;
  CHECK(1); if (omap16xx_power_initialize() != 0 || !fops || !thread) return puts("no driver"), 1;
  ext = false; run(5);
  CHECK(has("chg=off") && has("ext=0") && has("stat=wait"));
  CHECK(sscanf(text(), "bat_mv=%d bat_pct=%d ext=%d chg_ma=%d key=%d presses=%lu longs=%lu", &mv, &pct, &e, &ma, &key, &p, &l) == 7);   /* the launcher's format */
  CHECK(strstr(text(), " low=") - text() < 150 && strlen(text()) < 255);
  /* status output: steady, one change, both fault rates over their whole range */
  ext = true; level = false; run(1); CHECK(has("stat=wait")); run(8); CHECK(has("stat=low"));
  level = true; run(9); CHECK(has("stat=high"));
  for (int k = 0; k < 40; k++) { level = !level; for (int i = 0; i < 6; i++) { run(1.1); CHECK(!has("stat=slow") && !has("stat=fast") && !has("stat=odd")); } }
  for (double f = 1.0; f < 2.01; f += 0.1) { hz = f; run(9); CHECK(has("stat=slow")); }
  for (double f = 5.0; f < 7.01; f += 0.1) { hz = f; run(9); CHECK(has("stat=fast")); }
  hz = 0; level = false; run(9); CHECK(has("stat=low"));
  CHECK(put("off") == -EBUSY && !was_off); CHECK(put("nonsense") == -EINVAL); CHECK(put("bat 12345678901234567890") == -EINVAL);
#if UNIT == 200
  CHECK(has("chg=charge") && has("temp=-99") && strstr(text(), "bat_pct=-1")); CHECK(!strstr(text(), "gauge=") && !strstr(text(), "chg_now_ma="));
  run(60); CHECK(atoi(strstr(text(), "chg_s=") + 6) > 30);
  level = true; run(9); CHECK(has("chg=full") && strstr(text(), "bat_pct=100") && has("chg_s=0"));
  hz = 1.5; run(9); CHECK(has("chg=fault") && has("why=temperature")); hz = 6.1; run(9); CHECK(has("chg=fault") && has("why=battery")); hz = 0; run(9);
  CHECK(put("temp 31") == 7 && put("bat 4680") == 8); run(2); CHECK(has("temp=31") && strstr(text(), "bat_pct=100"));
  ext = false; run(2); CHECK(has("raw_mv=0") && strstr(text(), "bat_pct=-1") && has("chg=off") && has("temp=31"));       /* the USB reading is gone */
  static const int t[][2] = { {2500, 0}, {3074, 0}, {3129, 10}, {3359, 50}, {3585, 80}, {3846, 100}, {4200, 100} };
  for (unsigned i = 0; i < sizeof t / sizeof *t; i++) { char b[16]; snprintf(b, sizeof b, "bat %d", t[i][0]); put(b); run(2); sscanf(text(), "bat_mv=%d bat_pct=%d", &mv, &pct); CHECK(mv == t[i][0] && pct == t[i][1]); }
  int last = 0; for (int v = 3000; v < 4000; v += 3) { char b[16]; snprintf(b, sizeof b, "bat %d", v); put(b); run(2); sscanf(text(), "bat_mv=%d bat_pct=%d", &mv, &pct); CHECK(pct >= last && pct <= 100); last = pct; }
  run(700); CHECK(has("raw_mv=0") && has("temp=-99"));                                            /* too old */
#else
  CHECK(has("chgen=1") && has("gauge=0")); CHECK(put("bat 3700") == -EINVAL);
  tdiff = 128; run(40); CHECK(has("chg=pause") && has("why=temperature") && has("chgen=0")); tdiff = 116; run(40); CHECK(has("chgen=1"));
  bat = 4300; run(5); CHECK(has("chg=pause") && has("why=limit")); bat = 4000; run(60); CHECK(has("chgen=1"));
  ext = false; bat = 3400; was_off = false; run(25); CHECK(!was_off); run(90); CHECK(was_off); bat = 4000; was_off = false; run(30); CHECK(!was_off && has("low=0"));
#endif
  unsigned long p0, l0; sscanf(strstr(text(), "presses="), "presses=%lu longs=%lu", &p0, &l0);
  double t0 = now_us / 1e6; press[0] = t0 + 1; press[1] = t0 + 1.3; press[2] = t0 + 3; press[3] = t0 + 8; run(10);     /* a short and a long press */
  sscanf(strstr(text(), "presses="), "presses=%lu longs=%lu", &p, &l); CHECK(p == p0 + 1 && l == l0 + 1);
  ext = false; was_off = false; put("off"); CHECK(was_off && hold_clr);
  printf("nuvi %d: %s\n", UNIT, bad ? "FAILED" : "OK"); return bad != 0;
}
