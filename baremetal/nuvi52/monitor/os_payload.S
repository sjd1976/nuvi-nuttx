/* OS image carried behind the monitor (v10 autoboot).  OS_BIN is set by the
 * Makefile (empty file = monitor only, no autoboot).
 */
        .section .payload, "a"
        .balign 4
        .global g_os
        .global g_os_end
g_os:
        .incbin OS_BIN
        .balign 4
g_os_end:
