ENTRY(_start)
SECTIONS
{
  . = 0x00060000;
  .text : { KEEP(*(.text.entry)) *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { __data_start = .; *(.data*) __data_end = .; }
  .bss (NOLOAD) : { *(.bss*) *(COMMON) }
  ASSERT(SIZEOF(.bss) == 0, "no uninitialised globals: the loader copies only up to image_end")
  .image_end : { KEEP(*(.image_end)) }
  ASSERT(. < 0x0007e000, "image must not overlap the mode stacks at 0x7e000..0x80000")
  ASSERT(g_entry_regs == 0x0006006c, "entry registers: fixed address, read by the RAM build and ramprog/stockram.c")
  /DISCARD/ : { *(.comment*) *(.ARM.attributes*) *(.ARM.exidx*) *(.ARM.extab*) }
}
