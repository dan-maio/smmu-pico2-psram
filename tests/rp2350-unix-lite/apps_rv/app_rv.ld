/*
 * app_rv.ld - Flat zero-relocation RV32IMAC PIC linker script for dynamically
 *             loaded Hazard3 RISC-V userland apps (*-RV.BIN on FAT32 Part 1).
 *
 * Layout:
 *   offset 0x00: 16-byte upic_header_t (magic = URV3_MAGIC "URV3")
 *   offset 0x10: .text.app_entry (entry point) followed by helper .text/.rodata
 */

ENTRY(app_entry)

SECTIONS {
    . = 0x00000000;
    .upic : {
        KEEP(*(.upic_header))
        . = 0x10;
        KEEP(*(.text.app_entry))
        *(.text .text.*)
        *(.rodata .rodata.* .srodata .srodata.*)
        . = ALIGN(4);
    }
    /DISCARD/ : { *(.comment) *(.riscv.attributes) *(.eh_frame*) *(.data*) *(.bss*) *(.sdata*) *(.sbss*) }
}
