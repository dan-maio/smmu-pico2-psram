/*
 * rv_sup.ld - Linker script for the tiny Hazard3 RISC-V Core 1 supervisor.
 * Placed in dedicated top SRAM (0x2007E000 - 0x2007EFFF, 4 KB).
 *   0x2007E000: rv_trap_entry (256-byte aligned mtvec!)
 *   0x2007E100: rv_start      (fixed bootrom launch entry point!)
 */

ENTRY(rv_start)

MEMORY {
    RV_RAM (rwx) : ORIGIN = 0x2007E000, LENGTH = 4K
}

SECTIONS {
    .text 0x2007E000 : {
        KEEP(*(.rv_trap))
        . = 0x200;
        KEEP(*(.rv_start))
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > RV_RAM

    .data : ALIGN(4) {
        *(.data .data.*)
        *(.sdata .sdata.*)
        . = ALIGN(4);
    } > RV_RAM

    .bss (NOLOAD) : ALIGN(4) {
        __rv_bss_start = .;
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
        . = ALIGN(4);
        __rv_bss_end = .;
    } > RV_RAM

    /DISCARD/ : { *(.comment) *(.riscv.attributes) *(.eh_frame*) }
}
