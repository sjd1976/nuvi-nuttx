/* nüvi 52 bare-metal test image — header layout copied from stock fw_all.bin.
   The boot block checks only:
     [+0x04] -> u16 0xa55a        [+0x08] -> u16 0x064d (HWID 1613, must lie inside [0,L))
     [+0x10] = L, u32 at L = "LEND"
   then copies L bytes to 0x10032000 and calls 0x10032000 (ARM state). */
    .section .header, "ax"
    .arm
    .global _start
_start:
    ldr     pc, [pc, #0xc]          @ jump to word at +0x14 (same as stock)
    .word   magic_a55a              @ +0x04
    .word   hwid                    @ +0x08
    .word   hwid + 2                @ +0x0c (stock has hwid+2 here too)
    .word   lend - _start           @ +0x10  L
    .word   entry                   @ +0x14  entry point

    .text
    .arm
entry:
    msr     cpsr_c, #0xd3           @ SVC mode, IRQ+FIQ disabled: loader RTOS can't preempt us
    ldr     sp, =0x11c00000         @ stack well away from framebuffer (0x11d40000) and our code
    bl      main
1:  b       1b

    .global dcache_clean_all
dcache_clean_all:                   @ ARM926EJ-S: test, clean & invalidate D-cache, drain write buffer
2:  mrc     p15, 0, r15, c7, c14, 3
    bne     2b
    mov     r0, #0
    mcr     p15, 0, r0, c7, c10, 4
    bx      lr

    .section .tail, "a"
    .balign 2
magic_a55a: .hword 0xa55a
hwid:       .hword 0x064d
    .balign 4
lend:       .ascii "LEND"
    .word 0
