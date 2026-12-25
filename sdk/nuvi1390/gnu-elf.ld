/****************************************************************************
 * sdk/nuvi1390/gnu-elf.ld
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Relocatable ARM32 ELF linker script for NuttX flat-build loadable apps
 * and dlopen() LVGL plugins on Garmin nuvi 1390.
 ****************************************************************************/

SECTIONS
{
  .text 0x0 :
    {
      _stext = . ;
      *(.text)
      *(.text.*)
      *(.stub)
      *(.glue_7)
      *(.glue_7t)
      *(.gnu.linkonce.t.*)
      . = ALIGN(4);
      _etext = . ;
    }

  .rodata :
    {
      _srodata = . ;
      *(.rodata)
      *(.rodata.*)
      *(.gnu.linkonce.r.*)
      . = ALIGN(4);
      _erodata = . ;
    }

  .data :
    {
      _sdata = . ;
      *(.data)
      *(.data.*)
      *(.gnu.linkonce.d.*)
      . = ALIGN(4);
      _edata = . ;
    }

  .bss :
    {
      _sbss = . ;
      *(.bss)
      *(.bss.*)
      *(.gnu.linkonce.b.*)
      *(COMMON)
      . = ALIGN(4);
      _ebss = . ;
    }

  .init_array :
    {
      . = ALIGN(4);
      KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
      KEEP(*(.init_array))
    }

  .fini_array :
    {
      . = ALIGN(4);
      KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
      KEEP(*(.fini_array))
    }
}
