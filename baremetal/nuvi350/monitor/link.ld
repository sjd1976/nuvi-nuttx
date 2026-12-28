ENTRY(_start)
SECTIONS
{
  . = 0x10040000;
  .text : { KEEP(*(.text.entry)) *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { *(.data*) *(.bss*) *(COMMON) }   /* zeros are in the file: the loader clears nothing */
  .stack : { KEEP(*(.stack)) }
  .image_end : { KEEP(*(.image_end)) }
  ASSERT(. < 0x10060000, "keep the monitor below 128 KB")
  /DISCARD/ : { *(.comment*) *(.ARM.attributes*) *(.ARM.exidx*) *(.ARM.extab*) }
}
