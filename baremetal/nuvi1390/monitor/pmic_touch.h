/* Polled resistive touch through the PMIC (I2C0, slave 0x48) for the monitor; same register sequence as nuttx
 * sta206x_pmic.c / sta206x_touch.c.  Writes PMIC registers 0x07 (ADC start) and 0x08 (touch mode) only.  Every
 * wait is bounded and after TOUCH_MAXERR failures in a row the bus is left alone for good, so a dead PMIC or
 * panel costs a few ms and autoboot goes on.  Needs REG32, ticks() and TOUCH_IDLE(), called while waiting. */
#ifndef PMIC_TOUCH_H
#define PMIC_TOUCH_H
#define I2C0(o)      REG32(0x101f8000u + (o))
#define I2C_MTD      (1u << 19)
#define PMIC_ADDR    0x48u
#define TOUCH_MAXERR 3
#define TOUCH_Z_MIN  8                              /* pressed */
#define TOUCH_Z_POS  24                             /* firm enough for a position */
#define TOUCH_TOL    15                             /* two readings must agree */

static int touch_err = TOUCH_MAXERR;               /* off until touch_open() */
static uint32_t touch_cr = 0;
static int touch_r7 = -1, touch_r8 = -1;           /* as the loader left them */

static int i2c_wait(void)
{
  uint32_t t0 = ticks();
  while (!(I2C0(0x30) & I2C_MTD))
    if ((uint32_t)(t0 - ticks()) > TIMER_HZ / 500) return -1;                     /* 2 ms */
    else TOUCH_IDLE();
  I2C0(0x38) = I2C_MTD;
  return 0;
}

static int pmic_rd(uint8_t reg)
{
  uint32_t t0 = ticks();
  I2C0(0) = 0x13 | 0x180;                          /* flush both FIFOs: a stale byte shifts all later reads */
  while ((I2C0(0) & 0x180) && (uint32_t)(t0 - ticks()) < TIMER_HZ / 1000) ;
  I2C0(0x38) = 0xffffffffu;
  I2C0(0x0c) = (1u << 15) | 0x5000 | (PMIC_ADDR << 1);
  I2C0(0x10) = reg;
  if (i2c_wait() < 0) return -1;
  I2C0(0x38) = 0xffffffffu;
  I2C0(0x0c) = (1u << 15) | 0x5001 | (PMIC_ADDR << 1);
  if (i2c_wait() < 0) return -1;
  return (int)(I2C0(0x18) & 0xff);
}

static int pmic_wr(uint8_t reg, uint8_t val)
{
  if (reg != 0x07 && reg != 0x08) return -1;       /* nothing else is ever written from the monitor */
  I2C0(0x38) = 0xffffffffu;
  I2C0(0x0c) = (2u << 15) | 0x5000 | (PMIC_ADDR << 1);
  I2C0(0x10) = reg;
  I2C0(0x10) = val;
  return i2c_wait();
}

static int touch_conv(uint8_t ch)
{
  int st = 0x40, lo, hi;
  if (pmic_wr(0x08, ch) < 0 || pmic_wr(0x07, 0xce) < 0) return -1;
  for (int i = 0; i < 6 && (st & 0x40); i++) {
    uint32_t t0 = ticks();
    while ((uint32_t)(t0 - ticks()) < TIMER_HZ / 2800) TOUCH_IDLE();                /* ~360 us */
    if ((st = pmic_rd(0x07)) < 0) return -1;
  }
  if (st & 0x40) return -1;
  if ((lo = pmic_rd(0x09)) < 0 || (hi = pmic_rd(0x0a)) < 0) return -1;
  return lo | (hi & 3) << 8;
}

static int touch_on(void) { return touch_err < TOUCH_MAXERR; }

static void touch_open(void)
{
  touch_cr = I2C0(0);
  I2C0(0) = 0x13;                                  /* master, fast mode, enabled */
  touch_err = 0;
  if ((touch_r7 = pmic_rd(0x07)) < 0 || (touch_r8 = pmic_rd(0x08)) < 0) {
    touch_err = TOUCH_MAXERR; I2C0(0) = touch_cr;
  }
}

/* back to what the loader handed over */
static void touch_close(void)
{
  if (!touch_on()) return;
  pmic_wr(0x07, (uint8_t)touch_r7 & 0xbf);          /* without the start bit */
  pmic_wr(0x08, (uint8_t)touch_r8);
  I2C0(0) = touch_cr;
  touch_err = TOUCH_MAXERR;
}

/* One sample, ~3 ms untouched, ~6 ms touched.  Returns 0 (no information), else *pressed; *pos = x,y valid. */
static int touch_sample(int *pressed, int *pos, int *x, int *y)
{
  int v[2][3], ok = 1, n = 0;
  *pressed = *pos = 0;
  if (!touch_on()) return 0;
  do {
    for (int c = 0; c < 3 && ok; c++) ok = (v[n][c] = touch_conv((uint8_t)c)) >= 0;
  } while (ok && v[n][2] >= TOUCH_Z_MIN && ++n < 2);
  if (pmic_wr(0x07, 0) < 0 || pmic_wr(0x08, 5) < 0) ok = 0;                       /* ADC off, pen-detect standby */
  if (!ok) {
    if (++touch_err >= TOUCH_MAXERR) I2C0(0) = touch_cr;
    return 0;
  }
  touch_err = 0;
  if (n < 2) return 1;
  *pressed = 1;
  int dx = v[0][0] - v[1][0], dy = v[0][1] - v[1][1];
  if (v[0][2] < TOUCH_Z_POS || v[1][2] < TOUCH_Z_POS || dx > TOUCH_TOL || dx < -TOUCH_TOL ||
      dy > TOUCH_TOL || dy < -TOUCH_TOL) return 1;
  *pos = 1;
  db_touch_map((v[0][0] + v[1][0]) / 2, (v[0][1] + v[1][1]) / 2, x, y);
  return 1;
}
#endif
