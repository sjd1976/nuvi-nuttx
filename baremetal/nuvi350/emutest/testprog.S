/* Uploaded by the simulated host: prints a line through the monitor's API and returns 0x1234. */
.arm
.text
    push {r4, lr}
    mov r4, r0
    adr r0, msg
    mov r1, #6
    ldr r3, [r4, #4]
    mov lr, pc
    bx r3
    ldr r3, [r4, #16]          @ poll()
    mov lr, pc
    bx r3
    ldr r0, =0x1234
    pop {r4, lr}
    bx lr
msg: .ascii "hello\n\0\0"
    .ltorg
    .space 3001                @ odd length: ends in a short packet
