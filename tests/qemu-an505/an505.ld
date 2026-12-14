/*
 * an505.ld - QEMU mps2-an505 (one Cortex-M33, Secure state at reset).
 * Everything runs from SSRAM1 through its Secure alias at 0x10000000 (4 MB),
 * where QEMU's INITSVTOR0 finds the vector table. The swap area used by the
 * tests is SSRAM2/3 (Secure alias 0x38000000, 4 MB), outside this script.
 */

ENTRY(Reset_Handler)

MEMORY
{
  RAM (rwx) : ORIGIN = 0x10000000, LENGTH = 4M
}

SECTIONS
{
  .text :
  {
    KEEP(*(.vectors))
    *(.after_vectors)
    *(.text*)
    *(.rodata*)
    . = ALIGN(16);
    KEEP(*(.asset))
    KEEP(*(.init))
    KEEP(*(.fini))
    . = ALIGN(4);
  } > RAM

  .ARM.exidx : { *(.ARM.exidx*) } > RAM

  .init_array :
  {
    PROVIDE_HIDDEN(__init_array_start = .);
    KEEP(*(SORT(.init_array.*)))
    KEEP(*(.init_array*))
    PROVIDE_HIDDEN(__init_array_end = .);
  } > RAM

  .data : { . = ALIGN(4); *(.data*) . = ALIGN(4); } > RAM

  .bss (NOLOAD) :
  {
    . = ALIGN(8);
    __bss_start__ = .;
    *(.bss*)
    *(COMMON)
    . = ALIGN(8);
    __bss_end__ = .;
  } > RAM

  .heap (NOLOAD) :
  {
    . = ALIGN(8);
    end = .;
    __end__ = .;
    . += 64K;
    __heap_limit = .;
  } > RAM

  .stack (NOLOAD) :
  {
    . = ALIGN(8);
    . += 32K;
    __stack_top = .;
  } > RAM
}
