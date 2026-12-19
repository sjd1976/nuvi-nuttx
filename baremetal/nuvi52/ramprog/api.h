/* API table handed to RAM programs by the resident monitor (baremetal/usbdebug v9). */
#include <stdint.h>
struct api {
    uint32_t version;                               /* 1 */
    void (*print)(const char *s, int n);            /* text to the PC (nuvimon run shows it) */
    uint32_t (*ticks)(void);                        /* IRQ 39 tick count (1 kHz by default) */
    uint32_t (*timer)(void);                        /* free-running counter @0x8002a068, 914,062 Hz */
    void (*poll)(void);                             /* one monitor/USB service pass - call in long loops */
};
#define R32(a) (*(volatile uint32_t *)(a))
static inline int fmt_u32(char *p, uint32_t v) {    /* decimal, returns length */
    char t[10]; int n = 0; do { t[n++] = '0' + v % 10; v /= 10; } while (v);
    for (int i = 0; i < n; i++) p[i] = t[n - 1 - i];
    return n;
}
static inline void puts_(const struct api *a, const char *s) { int n = 0; while (s[n]) n++; a->print(s, n); }
