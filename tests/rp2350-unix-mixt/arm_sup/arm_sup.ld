/*
 * arm_sup.ld - Linker script for the Cortex-M33 Core 1 Guest Supervisor
 *              running under Hazard3 RISC-V Root (Option 1C).
 *
 * Placed in reserved SRAM 0x2007C000 - 0x2007EFFF (12 KB), directly below
 * the 1 KB shared RISC-V<->ARM RPC mailbox at 0x2007F000 and 3 KB stack top
 * at 0x20080000.
 */

ENTRY(arm_sup_start)

MEMORY
{
  ARMSUP (rwx) : ORIGIN = 0x2007C000, LENGTH = 12K
}

SECTIONS
{
  .vectors 0x2007C000 : {
    KEEP(*(.arm_vectors))
  } > ARMSUP

  .text : ALIGN(4) {
    KEEP(*(.arm_start))
    *(.text .text.*)
    *(.rodata .rodata.*)
    . = ALIGN(4);
  } > ARMSUP

  .data : ALIGN(4) {
    *(.data .data.*)
    . = ALIGN(4);
  } > ARMSUP

  .bss (NOLOAD) : ALIGN(4) {
    __arm_bss_start = .;
    *(.bss .bss.*)
    *(COMMON)
    . = ALIGN(4);
    __arm_bss_end = .;
  } > ARMSUP

  /DISCARD/ : {
    *(.comment) *(.note*) *(.ARM.exidx*) *(.ARM.extab*) *(.eh_frame*)
  }
}
