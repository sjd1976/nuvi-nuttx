/* M5 monitor entry (from m1/start.S): header + "M5WR" magic, mode stacks, exception vectors, probe helpers. */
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
    b entry2                     @ 0x10: ea000000
    .word 0x5257354d             @ 0x14: "M5WR": NuttX may warm-restart us (flag at 0x03dff000), see main.c
entry2:
    str r0, g_entry_r0
    adr r0, g_entry_regs
    stmia r0, {r0-r14}
    mrs r1, cpsr
    str r1, g_entry_cpsr
    @ one stack per mode, all IRQ/FIQ masked
    msr cpsr_c, #0xd7            @ abort
    ldr sp, =0x0007f800
    msr cpsr_c, #0xdb            @ undefined
    ldr sp, =0x0007f400
    msr cpsr_c, #0xd3            @ supervisor
    ldr sp, =0x0007f000
    msr cpsr_c, #0xd2            @ irq
    ldr sp, =0x0007ec00
    msr cpsr_c, #0xd1            @ fiq
    ldr sp, =0x0007e800
    msr cpsr_c, #0xdf            @ system (as handed over)
    ldr sp, =0x00080000
    bl main
1:  b 1b

.global g_entry_r0, g_entry_regs, g_entry_cpsr
g_entry_r0:   .word 0
g_entry_cpsr: .word 0
g_entry_regs: .space 60          @ r0..r14 as handed over (r0 slot overwritten; see g_entry_r0)

/* Vector table, copied to address 0 by main() if that memory is writable. */
.global vec_start, vec_end
.balign 4
vec_start:
    ldr pc, v0
    ldr pc, v1
    ldr pc, v2
    ldr pc, v3
    ldr pc, v4
    ldr pc, v5
    ldr pc, v6
    ldr pc, v7
v0: .word exc_0
v1: .word exc_1
v2: .word exc_2
v3: .word exc_3
v4: .word exc_4
v5: .word exc_5
v6: .word exc_6
v7: .word exc_7
vec_end:

/* exc_handler(type, frame[r0..r12,pc], spsr) returns only for a data abort
   during a probe; then the faulting (ARM) instruction is skipped. */
.macro EXC n, off
exc_\n:
    sub lr, lr, #\off
    stmdb sp!, {r0-r12, lr}
    mov r0, #\n
    mov r1, sp
    mrs r2, spsr
    bl exc_handler
    ldmia sp!, {r0-r12, lr}
    add lr, lr, #4
    movs pc, lr
.endm
EXC 0, 0      @ reset (should not happen)
EXC 1, 4      @ undefined instruction (ARM)
EXC 2, 4      @ swi
EXC 3, 4      @ prefetch abort
EXC 4, 8      @ data abort
EXC 5, 0      @ reserved
EXC 6, 4      @ irq
EXC 7, 4      @ fiq

/* Probe accessors: a data abort sets g_fault and skips the access. */
.global probe_read, probe_write
probe_read:
    ldr r0, [r0]
    bx lr
probe_write:
    str r1, [r0]
    bx lr

.section .rodata.identity,"a"
.balign 2
image_hwid: .hword 972
image_version: .hword 630
.section .image_end,"a"
.balign 4
image_end: .hword 0xa55a
