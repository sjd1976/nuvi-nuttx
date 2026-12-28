SECTIONS { . = 0x10100000; .text : { *(.text.first) *(.text*) *(.rodata*) *(.data*) *(.bss*) } }
