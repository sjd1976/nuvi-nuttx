/* nüvi 52 bare-metal startup (usbdebug v4). Header = stock fw_all layout.
   Startup = GarminOS sequence (MMU + caches off, I-cache on), plus per-mode stacks.
   Vectors: a table is COPIED to address 0 at runtime by install_vectors() (C), only after
   the ITCM check passes. Handlers here:
     IRQ  -> irq_c()                       (C)
     data abort -> if g_probing: set g_abort_hit, skip faulting instruction; else fatal
     undef / prefetch / swi / FIQ / reset -> fatal(code): paint screen, halt */
    .section .header, "ax"
    .arm
    .global _start
_start:
    ldr     pc, [pc, #0xc]
    .word   magic_a55a
    .word   hwid
    .word   hwid + 2
    .word   lend - _start
    .word   entry

    .text
    .arm
entry:
    mov     r0, lr                  @ the loader calls in system mode: its lr is banked
    msr     cpsr_c, #0xd3           @ SVC, IRQ+FIQ off
    mov     r1, #0
    mcr     p15, 0, r1, c1, c0, 0   @ MMU, D-cache, I-cache off (as GarminOS)
    mcr     p15, 0, r1, c7, c7, 0   @ invalidate I+D caches
    mcr     p15, 0, r1, c8, c7, 0   @ invalidate TLBs
    adr     r1, g_entry_regs        @ what the loader passed: r2..r12, lr (the others are not kept)
    str     r0, [r1, #56]
    add     r1, r1, #8
    stmia   r1, {r2-r12}
    mrc     p15, 0, r0, c1, c0, 0
    orr     r0, r0, #0x1000         @ I-cache on
    mcr     p15, 0, r0, c1, c0, 0
    msr     cpsr_c, #0xd2           @ IRQ mode stack
    ldr     sp, =0x11bf0000
    msr     cpsr_c, #0xd7           @ ABT mode stack
    ldr     sp, =0x11be0000
    msr     cpsr_c, #0xdb           @ UND mode stack
    ldr     sp, =0x11bd0000
    msr     cpsr_c, #0xd3           @ back to SVC
    ldr     sp, =0x11c00000
    bl      main
1:  b       1b
    .global g_entry_regs
g_entry_regs:
    .space  60                      @ r0..r14

/* ---- vector table template: copied to 0x00000000 (8 x ldr pc,[pc,#0x18] + 8 addresses) ---- */
    .global vec_template
    .global vec_template_end
vec_template:
    ldr     pc, [pc, #0x18]         @ reset
    ldr     pc, [pc, #0x18]         @ undef
    ldr     pc, [pc, #0x18]         @ swi
    ldr     pc, [pc, #0x18]         @ prefetch abort
    ldr     pc, [pc, #0x18]         @ data abort
    ldr     pc, [pc, #0x18]         @ reserved
    ldr     pc, [pc, #0x18]         @ IRQ
    ldr     pc, [pc, #0x18]         @ FIQ
    .word   v_reset, v_undef, v_swi, v_pabt, v_dabt, v_resv, v_irq, v_fiq
vec_template_end:

v_irq:
    sub     lr, lr, #4
    stmfd   sp!, {r0-r3, r12, lr}
    bl      irq_c
    ldmfd   sp!, {r0-r3, r12, pc}^

v_dabt:                             @ lr = faulting instruction + 8
    stmfd   sp!, {r0, r1}
    ldr     r0, =g_probing
    ldr     r1, [r0]
    cmp     r1, #0
    beq     2f
    ldr     r0, =g_abort_hit
    mov     r1, #1
    str     r1, [r0]
    ldmfd   sp!, {r0, r1}
    subs    pc, lr, #4              @ resume at the instruction AFTER the faulting load
2:  ldmfd   sp!, {r0, r1}
    mov     r0, #4
    b       fatal_asm
v_reset: mov r0, #0
    b       fatal_asm
v_undef: mov r0, #1
    b       fatal_asm
v_swi:   mov r0, #2
    b       fatal_asm
v_pabt:  mov r0, #3
    b       fatal_asm
v_resv:  mov r0, #5
    b       fatal_asm
v_fiq:   mov r0, #7
    b       fatal_asm
fatal_asm:
    msr     cpsr_c, #0xd3           @ SVC, interrupts off, use SVC stack
    ldr     sp, =0x11c00000
    bl      fatal                   @ C: paint screen, halt (no return)
3:  b       3b

    .global read_itcm_region
read_itcm_region:                   @ r0 = bank: select it, read ITCM region, restore selection
    mrc     p15, 0, r2, c9, c2, 0   @ save TCM selection (ARM1136)
    mcr     p15, 0, r0, c9, c2, 0
    mrc     p15, 0, r0, c9, c1, 1
    mcr     p15, 0, r2, c9, c2, 0
    bx      lr
    .global read_dtcm_region
read_dtcm_region:                   @ r0 = bank
    mrc     p15, 0, r2, c9, c2, 0
    mcr     p15, 0, r0, c9, c2, 0
    mrc     p15, 0, r0, c9, c1, 0
    mcr     p15, 0, r2, c9, c2, 0
    bx      lr
    .global read_tcm_select
read_tcm_select:
    mrc     p15, 0, r0, c9, c2, 0
    bx      lr
    .global icache_invalidate
icache_invalidate:
    mov     r0, #0
    mcr     p15, 0, r0, c7, c5, 0   @ invalidate entire I-cache (ARMv6)
    mcr     p15, 0, r0, c7, c5, 4   @ flush prefetch buffer
    bx      lr
    .global irq_enable_cpu
irq_enable_cpu:
    mrs     r0, cpsr
    bic     r0, r0, #0x80
    msr     cpsr_c, r0
    bx      lr
    .global irq_save
irq_save:                           @ returns old cpsr, disables IRQ
    mrs     r0, cpsr
    orr     r1, r0, #0x80
    msr     cpsr_c, r1
    bx      lr
    .global irq_restore
irq_restore:
    msr     cpsr_c, r0
    bx      lr

    .section .tail, "a"
    .balign 2
magic_a55a: .hword 0xa55a
hwid:       .hword 0x064d
            .hword 400              @ version, read by the original firmware's software list
    .balign 4
lend:       .ascii "LEND"
    .word 0
