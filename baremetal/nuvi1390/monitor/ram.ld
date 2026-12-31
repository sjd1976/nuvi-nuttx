ENTRY(_start)
SECTIONS
{
  . = 0x02000000;
  .text : { KEEP(*(.text.entry)) *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { __data_start = .; *(.data*) __data_end = .; }
  .bss (NOLOAD) : { *(.bss*) *(COMMON) }
  ASSERT(SIZEOF(.bss) == 0, "no uninitialised globals: the loader copies only up to image_end")
  .image_end : { KEEP(*(.image_end)) }
  
  /DISCARD/ : { *(.comment*) *(.ARM.attributes*) *(.ARM.exidx*) *(.ARM.extab*) }
}
