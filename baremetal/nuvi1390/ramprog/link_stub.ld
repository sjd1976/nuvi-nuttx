/* 4 KB stub directly below the slot image at 0x02100000; the last word is the mode word (mkslot1390.py) */
ENTRY(entry)
SECTIONS
{
  . = 0x020ff000;
  .text : { KEEP(*(.text.entry)) *(.text*) *(.rodata*) *(.data*) *(.bss*) *(COMMON) }
  ASSERT(. <= 0x020ffffc, "stub must stay below the slot image")
  /DISCARD/ : { *(.comment*) *(.ARM.attributes*) *(.ARM.exidx*) *(.ARM.extab*) }
}
