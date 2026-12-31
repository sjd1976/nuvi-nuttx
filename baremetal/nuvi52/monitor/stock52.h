/* Start the original firmware from the staging area.  Handed over as the preboot loader does it: USB disconnected,
 * all interrupt lines off, MMU and D-cache off, system mode with IRQ/FIQ masked, boot arguments in r9..r12.
 * The firmware sets up its own stacks, TCMs and vectors. */
#ifndef STOCK52_H
#define STOCK52_H

/* regs = r0..r14 as our image got them.  Reason 11 = the loader's update mode: the firmware would erase a region. */
static inline int stock_regs_ok(const volatile uint32_t *regs)
{ return regs[12] < 0x100 && regs[12] != 11 && regs[11] != 11 && regs[14] >= 0x10000000u && regs[14] < STOCK_LOAD; }

static inline int stock_cpu_ok(void)               /* MMU and D-cache off */
{ uint32_t v; __asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r"(v)); return (v & 5u) == 0; }

extern const uint32_t stock_tramp[], stock_tramp_end[];
/* r0 src, r1 dst, r2 dst end, r3 = &{r9..r12, entry}; position independent, no stack: it overwrites the monitor */
__asm__(".text\n.arm\n.balign 4\n.global stock_tramp, stock_tramp_end\nstock_tramp:\n"
        "1: ldmia r0!, {r4-r11}\n stmia r1!, {r4-r11}\n cmp r1, r2\n blo 1b\n"
        " ldmia r3!, {r9-r12}\n ldr r0, [r3]\n"
        " mov r1, #0\n mcr p15, 0, r1, c7, c10, 4\n mcr p15, 0, r1, c7, c5, 0\n mcr p15, 0, r1, c7, c5, 4\n"
        " mov r2, #0\n mov r3, #0\n"
        " msr cpsr_c, #0xdf\n bx r0\nstock_tramp_end:\n");

/* STAGE_IMG -> dest, started there with args = r9..r12.  Everything must have been checked before; no return. */
static inline void __attribute__((noreturn)) hand_over(uint32_t dest, uint32_t len, const volatile uint32_t *args)
{
  volatile uint32_t *t = (volatile uint32_t *)TRAMP_ADDR;
  uint32_t n = (uint32_t)(stock_tramp_end - stock_tramp), st;

  (void)irq_save();
  INTRTXE = 0; INTRRXE = 0; INTRUSBE = 0;
  POWER = 0;                                       /* USB off the bus */
  (void)INTRUSB; (void)INTRTX; (void)INTRRX;
  CIRQ_DIS_L = 0xffffffffu; CIRQ_DIS_H = 0xffffffffu;
  st = GPT_STA; GPT_ACK = st;

  for (uint32_t i = 0; i < n; i++) t[i] = stock_tramp[i];
  for (uint32_t i = 0; i < 4; i++) t[n + i] = args[i];                /* r9..r12 */
  t[n + 4] = dest;
  icache_invalidate();
  register uint32_t r0 __asm__("r0") = STAGE_IMG;
  register uint32_t r1 __asm__("r1") = dest;
  register uint32_t r2 __asm__("r2") = dest + len;
  register uint32_t r3 __asm__("r3") = TRAMP_ADDR + 4 * n;
  register uint32_t ip __asm__("r12") = TRAMP_ADDR;
  __asm__ volatile ("msr cpsr_c, #0xdf\n bx r12" :: "r"(r0), "r"(r1), "r"(r2), "r"(r3), "r"(ip) : "memory");
  for (;;) ;
}

static inline void __attribute__((noreturn)) stock_go(const struct db_slot *s, const volatile uint32_t *regs)
{
  ((volatile uint32_t *)STAGE_IMG)[GIR_PATCH / 4] = GIR_NEW;       /* old value checked by db_check_image_52 */
  hand_over(STOCK_LOAD, s->copy_len, regs + 9);
}

/* Garmin's loader in its USB update mode, as on the 1390: reason 4 = connect USB and wait: no corner test, no
 * countdown, no look at region 0x0e.  Left by switching the unit off. */
static inline void __attribute__((noreturn)) loader_go(void)
{
  static const uint32_t args[4] = { 0, 0, 0, 4 };
  hand_over(LOADER_LOAD, LOADER_SECT * 512u, args);
}
#endif
