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
    /* 16-byte leading guard: prevents GCC -O3 pre-increment (sym - 4) literal
     * pool relocations from falling into the unmapped gap before .rdata, which
     * causes WinCE 5.2 demand-pager RelocatePage to fail with 0xC0000005. */
    LONG(0); LONG(0); LONG(0); LONG(0);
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
    LONG(0); LONG(0); LONG(0); LONG(0);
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
