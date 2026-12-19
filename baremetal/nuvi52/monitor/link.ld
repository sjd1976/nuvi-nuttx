ENTRY(_start)
SECTIONS {
    . = 0x10032000;
    .header : { KEEP(*(.header)) }
    .text   : { *(.text*) *(.rodata*) }
    .data   : { *(.data*) }
    .bss    : { *(.bss*) *(COMMON) }
    .payload : { KEEP(*(.payload)) }
    .tail   : { KEEP(*(.tail)) }
    /DISCARD/ : { *(.ARM.*) *(.comment) }
}
