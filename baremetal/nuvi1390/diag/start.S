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
    msr cpsr_c, #0xdf
    ldr sp, =0x00080000
    bl main
1:  b 1b
.section .rodata.identity,"a"
.balign 2
image_hwid: .hword 972
image_version: .hword 630
.section .image_end,"a"
.balign 4
image_end: .hword 0xa55a
