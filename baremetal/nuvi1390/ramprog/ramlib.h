/* Small helpers for RAM programs that use the monitor's headers (mnand_ro.h, stockboot.h). */
#ifndef RAMLIB_H
#define RAMLIB_H
#include <stdint.h>
struct api { uint32_t version; void (*print)(const char *, int); uint32_t (*ticks)(void);
             uint32_t (*timer)(void); void (*poll)(void); };
static const struct api *A;
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define TIMER_HZ 3250000u
#define MRC(op1, crn, crm, op2) ({ uint32_t _v; \
  __asm__ volatile ("mrc p15, " #op1 ", %0, " #crn ", " #crm ", " #op2 : "=r"(_v)); _v; })
static inline uint32_t ticks(void) { return REG32(0x101e3044u); }          /* counts down */
static inline void delay_us(uint32_t us)
{ uint32_t t0 = ticks(), n = us * 13u / 4u; while ((uint32_t)(t0 - ticks()) < n) ; }
static inline void cache_sync(void)
{
  __asm__ volatile ("1: mrc p15, 0, r15, c7, c14, 3\n bne 1b\n"
                    "mov r0, #0\n mcr p15, 0, r0, c7, c10, 4\n mcr p15, 0, r0, c7, c5, 0" ::: "r0", "cc", "memory");
}
static inline void pr(const char *s) { int n = 0; while (s[n]) n++; A->print(s, n); }
static inline void hx(uint32_t v)
{ char b[8]; for (int i = 0; i < 8; i++) b[i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15]; A->print(b, 8); }
static inline void kv(const char *k, uint32_t v) { pr(k); pr("="); hx(v); pr("  "); }

/* what the preboot loader handed to the resident monitor (its g_entry_regs, r0..r14) */
#define RES_REGS ((const volatile uint32_t *)0x0006006cu)
static inline int res_ok(void)
{ return REG32(0x60000) == 0xea000002u && REG32(0x60010) == 0xea000000u && REG32(0x60014) == 0x5257354du; }
#endif
