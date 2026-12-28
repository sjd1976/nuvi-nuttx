/* nuvi 350 (HWID 476) RAM image, started by Garmin's loader from
 * SD:/Garmin/Updater/0476/ldr.bin at 0x10040000. The stack lives inside the image,
 * so nothing outside the loader's own copy window and the framebuffer is written. */
.syntax unified
.arm
.section .text.entry,"ax"
.global _start
_start:
    b entry
    .word image_end
    .word image_hwid
    .word image_version
entry:
    mov r0, r12              @ loader hand-off mode
    mrs r1, cpsr
    mov r2, lr
    mov r3, sp
    msr cpsr_c, #0xdf        @ system mode, IRQ + FIQ masked
    ldr sp, =stack_top
    bl main
1:  b 1b
.ltorg
.section .rodata.identity,"a"
.balign 2
#ifndef HWID
#define HWID 476
#define SWVER 620
#endif
image_hwid: .hword HWID
image_version: .hword SWVER
.section .stack,"aw",%progbits
.balign 8
.space 4096
stack_top:
.section .image_end,"a"
.balign 4
image_end: .hword 0xa55a
.hword 0
