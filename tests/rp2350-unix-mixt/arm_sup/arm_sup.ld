/*
 * arm_sup.ld - Linker script for the Cortex-M33 Core 1 Guest Supervisor
 *              running under Hazard3 RISC-V Root (Option 1C).
 *
 * Placed in reserved SRAM 0x2007A000 - 0x2007EFFF (20 KB: the supervisor,
 * the C++ runtime of the apps with libsupc++ and the unwinder; it is full:
 * moving it made the RISC-V root's SD init fail), directly below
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

  /* The apps' C++ runtime (libsupc++, libgcc's unwinder, newlib's string
   * functions), its data and the unwind tables, from __arm_urt_start (32-byte
   * aligned: right after the vectors) to __arm_urt_end: MPU region 4 lets
   * all run and read it, none write it (arm_sup.c). An app in user mode
   * runs it in its own thread; what it calls that uses the supervisor's
   * data is gated (arm_rt_gate). */
  .urt : ALIGN(32) {
    __arm_urt_start = .;
    *libsupc++.a:*(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.*)
    *libgcc.a:*(.text .text.* .rodata .rodata.* .data .data.* .bss .bss.*)
    *libc_nano.a:*(.text .text.* .rodata .rodata.*)
    *(.urt_data)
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
    __arm_urt_end = .;
    __arm_urt_limit = ALIGN(32) - 32; /* MPU region 4's last 32 bytes */
  } > ARMSUP

  /* Code: region 4 may reach into its first 31 bytes (read only anyway). */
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

  /* Below the supervisor's stack (0x2007F400..0x20080000, 3 KB): what does
   * not fit above, not loaded; the stack keeps at least 2.5 KB. */
  .bss_stk 0x2007F400 (NOLOAD) : {
    *(.bss_stk)
  }
  ASSERT(SIZEOF(.bss_stk) <= 512 + 64, "arm_sup: .bss_stk leaves the stack less than 2.5 KB")

  /DISCARD/ : {
    *(.comment) *(.note*) *(.eh_frame*)
  }
}
