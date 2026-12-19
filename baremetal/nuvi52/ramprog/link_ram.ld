ENTRY(prog_main)
SECTIONS {
    . = 0x10800000;                    /* RAM loader window 0x10800000..0x117fffff */
    .text : { KEEP(*(.text.entry)) *(.text*) *(.rodata*) }
    .data : { *(.data*) }
    .bss  : { *(.bss*) *(COMMON) }
    /DISCARD/ : { *(.ARM.*) *(.comment) }
}
