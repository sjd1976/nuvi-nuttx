/* Start the original firmware from the staging area.  Shared by the monitor and ramprog/stockram.c.
 *
 * State handed over = what the preboot loader leaves on a normal start: USB disconnected (POWER bit 6 off,
 * glue bit 9 on, GPIO 29 high = external USB path off), system mode, IRQ/FIQ masked, boot arguments in
 * r9..r12, LCD/SDRAM/clocks untouched.  Differences: MMU and D-cache are already off (the firmware's entry
 * switches them off itself), and the moviNAND may have been re-initialised (it does its own CMD0 init).
 * The VIC and timers are not touched: neither the monitor nor the stub ever changed them.
 * Only offered after a start from the preboot loader; after NuttX too much hardware has been reprogrammed. */
#ifndef STOCKBOOT_H
#define STOCKBOOT_H

#define SNAP_WORDS 181u                             /* main.c snap_rng[]; checked there */
#define LOADER_LR 0x000303e3u                      /* return address into the loader's boot call (6.30) */

/* regs = r0..r14 as our image got them.  Reason 11 = the loader came from its update mode: never pass that on. */
static inline int stock_regs_ok(const volatile uint32_t *regs)
{ return regs[14] == LOADER_LR && regs[12] < 0x100 && regs[12] != 11; }

static inline int stock_cpu_ok(void) { return (MRC(0, c1, c0, 0) & 5u) == 0; }           /* MMU and D-cache off */

extern const uint32_t stock_tramp[], stock_tramp_end[];
/* r0 src, r1 dst, r2 dst end, r3 = &{r9..r12, entry}; position independent, no stack: it overwrites the monitor */
__asm__(".text\n.arm\n.balign 4\n.global stock_tramp, stock_tramp_end\nstock_tramp:\n"
        "1: ldmia r0!, {r4-r11}\n stmia r1!, {r4-r11}\n cmp r1, r2\n blo 1b\n"
        " ldmia r3!, {r9-r12}\n ldr r0, [r3]\n"
        " mov r1, #0\n mcr p15, 0, r1, c7, c10, 4\n mcr p15, 0, r1, c7, c5, 0\n"
        " mov r2, #0\n mov r3, #0\n"
        " msr cpsr_c, #0xdf\n bx r0\nstock_tramp_end:\n");

/* The glue register as the loader left it, from the resident monitor's entry snapshot at 0x7c000 (word 0x204 of the
 * last range: 0x10200200, 16 bytes); without a snapshot the current value. */
static inline uint32_t glue_at_entry(void)
{
  const volatile uint32_t *snap = (const volatile uint32_t *)0x0007c000u;
  uint32_t n = snap[1];
  return snap[0] == 0x50414e53u && n == SNAP_WORDS ? snap[2 + n - 3] : REG32(0x10200204u);
}

/* Everything must have been checked before; no return. */
static inline void __attribute__((noreturn)) hand_over(uint32_t dest, uint32_t len, const volatile uint32_t *args)
{
  volatile uint32_t *t = (volatile uint32_t *)TRAMP_ADDR;
  uint32_t n = (uint32_t)(stock_tramp_end - stock_tramp);
  volatile uint8_t *usb = (volatile uint8_t *)0x10200000u;
  volatile uint16_t *glue = (volatile uint16_t *)0x10200204u;

  *(volatile uint16_t *)(usb + 0x06) = 0;          /* INTRTXE, INTRRXE, INTRUSBE */
  *(volatile uint16_t *)(usb + 0x08) = 0;
  usb[0x0b] = 0;
  usb[1] = usb[1] & (uint8_t)~0x40;
  *glue = (uint16_t)(glue_at_entry() | 0x200);     /* connect_variant() changed other bits too */
  REG32(0x101e4004) = 1u << 29;                    /* GPIO 29 high */

  for (uint32_t i = 0; i < n; i++) t[i] = stock_tramp[i];
  for (uint32_t i = 0; i < 4; i++) t[n + i] = args[i];                /* r9..r12 */
  t[n + 4] = dest;
  cache_sync();
  register uint32_t r0 __asm__("r0") = STAGE_IMG;
  register uint32_t r1 __asm__("r1") = dest;
  register uint32_t r2 __asm__("r2") = dest + len;
  register uint32_t r3 __asm__("r3") = TRAMP_ADDR + 4 * n;
  register uint32_t ip __asm__("r12") = TRAMP_ADDR;
  __asm__ volatile ("msr cpsr_c, #0xdf\n bx r12" :: "r"(r0), "r"(r1), "r"(r2), "r"(r3), "r"(ip) : "memory");
  for (;;) ;
}

static inline void __attribute__((noreturn)) stock_go(const struct db_slot *s, const volatile uint32_t *regs)
{ hand_over(STOCK_LOAD, s->copy_len, regs + 9); }

/* Garmin's loader in its USB update mode, as Garmin's own software starts it: system mode, reason in r12.  Reason 4
 * = connect USB and wait: no corner test, no countdown, no look at region 0x0e.  Left by switching the unit off. */
static inline void __attribute__((noreturn)) loader_go(void)
{
  static const uint32_t args[4] = { 0, 0, 0, 4 };
  hand_over(LOADER_LOAD, LOADER_SECT * 512u, args);
}
#endif
