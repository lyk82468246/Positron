/*
 * positron_accel/cegcc/wince_dll.ld - Minimal PE DLL linker script for CeGCC
 * on Windows Mobile 6.1 / 6.5 (CE 5.2 Slot-60/61 loader) & WM 5.0 / CE 5.0.
 * Merges .bss into .data and discards .idata so the DLL has 0 external imports.
 */
OUTPUT_FORMAT(pei-arm-wince-little)
SECTIONS
{
  . = SIZEOF_HEADERS;
  . = ALIGN(__section_alignment__);

  .text __image_base__ + ( __section_alignment__ < 0x1000 ? . : __section_alignment__ ) :
  {
    *(.text)
    *(.text.*)
    *(.glue_7t)
    *(.glue_7)
    *(.rdata_runtime_pseudo_reloc)
  }

  .rdata BLOCK(__section_alignment__) :
  {
    *(.rdata)
    *(.rdata.*)
    *(.rodata)
    *(.rodata.*)
  }

  .edata BLOCK(__section_alignment__) :
  {
    *(.edata)
  }

  .data BLOCK(__section_alignment__) :
  {
    *(.data)
    *(.data.*)
    *(.bss)
    *(.bss.*)
    *(COMMON)
  }

  .reloc BLOCK(__section_alignment__) :
  {
    *(.reloc)
  }

  /DISCARD/ :
  {
    *(.idata*)
    *(.drectve)
    *(.comment)
    *(.ARM.attributes)
  }
}
