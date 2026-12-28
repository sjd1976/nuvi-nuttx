ENTRY(_start)
SECTIONS
{
  . = 0x10040000;
  .text : { KEEP(*(.text.entry)) *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { *(.data*) }
  .bss (NOLOAD) : { *(.bss*) *(COMMON) }
  ASSERT(SIZEOF(.bss) == 0, "no uninitialized globals: the loader copies only the file")
  .stack : { KEEP(*(.stack)) }
  .image_end : { KEEP(*(.image_end)) }
  ASSERT(. < 0x10050000, "keep the diagnostic below 64 KB")
  /DISCARD/ : { *(.comment*) *(.ARM.attributes*) *(.ARM.exidx*) *(.ARM.extab*) }
}
