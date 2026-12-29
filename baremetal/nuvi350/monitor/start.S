/* nuvi 350 USB RAM monitor entry: SD:/Garmin/Updater/0476/ldr.bin, loaded at 0x10040000.
 * Stack (also used by programs started with 'X') is inside the image. */
.syntax unified
.cpu arm926ej-s
.arm
.section .text.entry,"ax"
.global _start
_start:
    b entry
    .word image_end
    .word image_hwid
    .word image_version
entry:
    mrs r0, cpsr
    mov r1, r12
    msr cpsr_c, #0xdf        @ system mode, IRQ + FIQ masked
    ldr sp, =stack_top
    bl main
1:  b 1b
.ltorg
.section .rodata.identity,"a"
.balign 2
#ifdef NUVI200
image_hwid: .hword 660
image_version: .hword 360
#else
image_hwid: .hword 476
image_version: .hword 620
#endif
.section .stack,"aw",%progbits
.balign 8
.space 16384
stack_top:
.section .image_end,"a"
.balign 4
.global image_end
image_end: .hword 0xa55a
.hword 0
