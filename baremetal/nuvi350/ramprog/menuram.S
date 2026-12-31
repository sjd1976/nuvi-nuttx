/* nuvi 200: starts a new start menu (../monitor/dual200.bin) from RAM, as after power-on.  Nothing is flashed; RESET or
 * power off brings the installed one back.  nuvimon.py --device 350 run menuram.bin */
.syntax unified
.cpu arm926ej-s
.arm
.section .text.first,"ax"
    msr cpsr_c, #0xdf
    ldr r0, =0xfffb4018             @ USB off, then 0.2 s for the PC to notice
    mov r1, #0
    strh r1, [r0]
    ldr r0, =0xfffb040c
    ldr r1, [r0]
    bic r1, r1, #0x40000
    str r1, [r0]
    ldr r0, =0xfffbc410
    ldr r1, [r0]
1:  ldr r2, [r0]
    sub r2, r2, r1
    cmp r2, #6656
    blo 1b
    adr r0, copy                    @ the copy loop must not be where the image goes
    ldr r1, =0x11e00000
    mov r2, #(copy_end - copy)
2:  ldr r3, [r0], #4
    str r3, [r1], #4
    subs r2, r2, #4
    bne 2b
    ldr r4, =image
    ldr r5, =0x10040000
    ldr r6, =image_end
    mov r3, #0
    mcr p15, 0, r3, c7, c5, 0
    ldr pc, =0x11e00000
.ltorg
copy:
1:  ldr r3, [r4], #4
    str r3, [r5], #4
    cmp r4, r6
    blo 1b
    mov r3, #0
    mcr p15, 0, r3, c7, c5, 0
    mov r12, #0
    mov r5, #0x10000000
    orr r5, r5, #0x40000
    bx r5
copy_end:
.balign 4
image: .incbin "../monitor/dual200.bin"
.balign 4
image_end:
