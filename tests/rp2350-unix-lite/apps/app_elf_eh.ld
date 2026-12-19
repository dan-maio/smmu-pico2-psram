/*
 * app_elf_eh.ld - app_elf.ld for RISC-V C++ apps and libraries with
 *                 exceptions, used with -r the same way.
 *
 * RISC-V unwinds with DWARF frame tables (.eh_frame), not ARM's
 * .ARM.exidx: they are kept here, in one section that starts with
 * crtbegin-rv.o's (its constructor registers the tables with the
 * unwinder of the OS or rv_sup) and ends with crtend-rv.o's zero word.
 * Link crtbegin-rv.o first and crtend-rv.o last. .gcc_except_table (the
 * catch tables) goes with the constants.
 */
SECTIONS {
    .text : {
        *(.text.app_entry)
        *(.text .text.*)
    }
    .rodata : {
        *(.rodata .rodata.*)
        *(.srodata .srodata.*)
        *(.gcc_except_table .gcc_except_table.*)
    }
    .eh_frame : {
        KEEP(*(.eh_frame))
    }
    .unix_share : {
        KEEP(*(.unix_share))
    }
    .init_array : {
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
    }
    .fini_array : {
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array))
    }
    .data : {
        *(.data .data.*)
        *(.sdata .sdata.*)
    }
    .bss : {
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
    }
}
