/*
 * arm_sup.ld - Linker script for the Cortex-M33 Core 1 Guest Supervisor
 *              running under Hazard3 RISC-V Root (Option 1C).
 *
 * Placed in reserved SRAM 0x2007A000 - 0x2007EFFF (20 KB: the supervisor,
 * the C++ runtime of the apps with libsupc++ and the unwinder), directly below
 * the 1 KB shared RISC-V<->ARM RPC mailbox at 0x2007F000 and 3 KB stack top
 * at 0x20080000.
 */

ENTRY(arm_sup_start)

MEMORY
{
  ARMSUP (rwx) : ORIGIN = 0x2007A000, LENGTH = 20K
}

SECTIONS
{
  .vectors 0x2007A000 : {
    KEEP(*(.arm_vectors))
  } > ARMSUP

  .text : ALIGN(4) {
    KEEP(*(.arm_start))
    *(.text .text.*)
    *(.rodata .rodata.*)
    . = ALIGN(4);
  } > ARMSUP

  /* The unwind tables of arm_sup's own code (libsupc++'s __cxa_throw and
   * friends): the unwinder starts there when an app throws. */
  .ARM.extab : ALIGN(4) {
    *(.ARM.extab* .gnu.linkonce.armextab.*)
  } > ARMSUP

  .ARM.exidx : ALIGN(4) {
    __exidx_start = .;
    *(.ARM.exidx* .gnu.linkonce.armexidx.*)
    __exidx_end = .;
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
    *(.comment) *(.note*) *(.eh_frame*)
  }
}
