ENTRY(entry)
SECTIONS
{
  . = 0x01000000;
  .text : { KEEP(*(.text.entry)) *(.text*) *(.rodata*) *(.data*) *(.bss*) *(COMMON) }
  /DISCARD/ : { *(.comment*) *(.ARM.attributes*) *(.ARM.exidx*) *(.ARM.extab*) }
}
