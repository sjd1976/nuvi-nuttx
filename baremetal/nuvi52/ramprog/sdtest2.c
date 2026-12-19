/* sdtest2: same read-only test on MSDC host 2 (0x80030000, clock gate bit 16).
 * Host 2 has no card detect; the PS check is skipped. */
#define H_BASE 0x80030000u
#define H_GATE 16
#include "sdtest.c"
