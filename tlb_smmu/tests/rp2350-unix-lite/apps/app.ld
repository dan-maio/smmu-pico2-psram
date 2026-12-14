/*
 * app.ld - Position-independent flat binary linker script for PIC userland
 *          apps loaded from FAT32 Partition 1 into SRAM execution slots.
 */

SECTIONS {
    . = 0x00000000;
    .header : {
        KEEP(*(.upic_header))
    }
    .text : ALIGN(4) {
        *(.text.app_entry)
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    }
    /DISCARD/ : {
        *(.comment) *(.ARM.*) *(.note*) *(.eh_frame*) *(.bss*) *(.data*)
    }
}
