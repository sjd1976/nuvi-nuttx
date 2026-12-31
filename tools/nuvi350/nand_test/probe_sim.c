/* The real nandprobe.c on the simulated chip, as a library for test_backup.py. */
#include "sim.h"
#include <sys/mman.h>
uint8_t sim_r8(uint32_t a); void sim_w8(uint32_t a, uint8_t v);
static uint8_t p_r8(uint32_t a) { return (a & ~7u) == 0x0a000000u ? 0xff : sim_r8(a); }       /* no second chip */
static void p_w8(uint32_t a, uint8_t v) { if ((a & ~7u) != 0x0a000000u) sim_w8(a, v); }
#include "nandprobe_sim.c"
static void (*g_print)(const char *, int);
static void print(const char *s, int n) { g_print(s, n); }
static uint32_t zero(void) { return 0; }
static void nop(void) { }
int probe_init(void) { static int done; if (!done++) { sim_init(); return mmap((void *)0x10100000, 0x1a00000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == (void *)0x10100000; } sim_erase_all(); return 1; }
void probe_flash(uint32_t blk, const uint8_t *d, uint32_t n) { loader_write(blk, d, n, 1); }
void probe_flip(uint32_t blk, uint32_t page, uint32_t bit) { flip(blk, page, bit); }
uint32_t probe_run(void (*p)(const char *, int)) { static const struct api a = { 1, print, zero, zero, nop }; g_print = p; return nandprobe(&a); }
uint32_t probe_writes(void) { return S->nprog + S->nerase + S->broken; }
int omap16xx_nand_initialize_new(void) { return -1; }
