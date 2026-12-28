/* Watchdog test: arm the OMAP 32 kHz watchdog for 4 s, print, then hang on purpose.
 * Expected: the SoC resets and the loader starts the monitor from the SD card again. */
.syntax unified
.cpu arm926ej-s
.arm
.text
    push {r4, lr}
    mov r4, r0
    ldr r3, =0xfffeb000
    ldr r1, =0xaaaa            @ stop it before changing the settings
    bl spr
    ldr r1, =0x5555
    bl spr
    mov r1, #0x20              @ prescaler /1
    str r1, [r3, #0x24]
    bl posted
    ldr r1, =0xfffe0000        @ counts up at 32768 Hz: 0x20000 ticks = 4 s
    str r1, [r3, #0x2c]
    bl posted
    ldr r1, [r3, #0x30]
    mvn r1, r1                 @ any change of this value reloads the counter
    str r1, [r3, #0x30]
    bl posted
    ldr r1, =0xbbbb
    bl spr
    ldr r1, =0x4444
    bl spr
    adr r0, msg
    mov r1, #(msg_end - msg)
    ldr r2, [r4, #4]
    mov lr, pc
    bx r2
1:  b 1b
spr:
    str r1, [r3, #0x48]
posted:
    ldr r2, [r3, #0x34]
    tst r2, #0x1f
    bne posted
    bx lr
msg: .ascii "watchdog armed for 4 s, hanging now\n"
msg_end:
.balign 4
.ltorg
