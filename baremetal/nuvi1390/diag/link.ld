ENTRY(_start)
SECTIONS
{
  . = 0x00060000;
  .text : { KEEP(*(.text.entry)) *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { *(.data*) }
  .bss (NOLOAD) : { *(.bss*) *(COMMON) }
  ASSERT(SIZEOF(.bss) == 0, "diagnostic requires no uninitialized globals")
  .image_end : { KEEP(*(.image_end)) }
  ASSERT(. < 0x00080000, "diagnostic must not overlap its stack")
  /DISCARD/ : { *(.comment*) *(.ARM.attributes*) *(.ARM.exidx*) *(.ARM.extab*) }
}
