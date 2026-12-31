/* The little of NuttX that the power driver uses. */
#pragma once
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#define FAR
#define OK 0
#define SEC2TICK(s) ((s) * 100)
#define clock_t uint32_t
#define irqstate_t int
struct file { off_t f_pos; };
struct file_operations { ssize_t (*read)(struct file *, char *, size_t); ssize_t (*write)(struct file *, const char *, size_t); };
uint32_t getreg32(uint32_t a); void putreg32(uint32_t v, uint32_t a);
uint16_t getreg16(uint32_t a); void putreg16(uint16_t v, uint32_t a);
clock_t clock_systime_ticks(void);
int nxsig_usleep(uint32_t us);
int kthread_create(const char *name, int prio, int stack, int (*f)(int, char **), char **argv);
int register_driver(const char *path, const struct file_operations *f, int mode, void *priv);
int enter_critical_section(void); void leave_critical_section(int f); int up_irq_save(void);
int omap16xx_touch_aux(int ch); int omap16xx_power_initialize(void);
