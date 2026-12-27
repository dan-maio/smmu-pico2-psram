/*
 * rv_sup.ld - Linker script for the Hazard3 RISC-V Core 1 supervisor (ARM
 * root), with the C and C++ runtime of RISC-V guests. Two parts:
 *   - SRAM, 0x2007C000 - 0x2007DFFF (8 KB): the supervisor, the C core of
 *     guests (rv_rt.c: heap, exit, errno, atexit, ...), newlib's string
 *     functions, all the variables. Core 0 copies it there (rv_sup.bin).
 *       0x2007C000: rv_trap_entry (256-byte aligned mtvec)
 *       0x2007C1F8: the export table's address, then &g_rv_api
 *       0x2007C200: rv_start
 *   - flash, 0x103F0000 (64 KB): libsupc++ and libgcc (the DWARF unwinder),
 *     their frame tables. Part of the ARM root's image (rv_sup_xip.bin,
 *     unix.ld), run in place: only task code calls it, never the
 *     scheduler loop where Core 1 parks during a flash write.
 */

ENTRY(rv_start)

MEMORY {
    RV_RAM (rwx) : ORIGIN = 0x2007C000, LENGTH = 8K
    RV_XIP (rx)  : ORIGIN = 0x103F0000, LENGTH = 64K
}

SECTIONS {
    /* First: the linker gives an input section to the first rule that
     * matches it, so libsupc++'s and libgcc's code goes here. */
    .xip : ALIGN(4) {
        /* rv_sup's own code in flash, alone in a power of two from the
         * start (NAPOT): PMP entry 5 keeps a task in user mode out of it,
         * so its calls fault (the gate); it may run the rest (rv_sup.c). */
        __rv_xsup = .;
        *(.xip_text)
        . = ORIGIN(RV_XIP) + (1 << LOG2CEIL(. - ORIGIN(RV_XIP)));
        __rv_xsup_end = .;
        *libsupc++.a:*(.text .text.* .rodata .rodata.* .srodata .srodata.*)
        *libgcc.a:*(.text .text.* .rodata .rodata.* .srodata .srodata.*)
        *unwind-dw2-fde.o(.text .text.* .rodata .rodata.* .srodata .srodata.*)
        . = ALIGN(4);
        /* The frame tables (registered at start, rv_rt.c), then the
         * C++ exception tables. */
        __eh_frame_start = .;
        KEEP(*(.eh_frame))
        LONG(0)
        *(.gcc_except_table .gcc_except_table.*)
        /* Constructors of libsupc++, if any (rv_rt_init runs them). */
        . = ALIGN(4);
        __rv_init_start = .;
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        __rv_init_end = .;
    } > RV_XIP

    .text 0x2007C000 : {
        KEEP(*(.rv_trap))
        . = 0x1F8;
        LONG(rv_sup_export_tab)
        LONG(g_rv_api)
        KEEP(*(.rv_start))
        *(.text .text.*)
        *(.rodata .rodata.* .srodata .srodata.*)
        . = ALIGN(4);
    } > RV_RAM

    .data : ALIGN(4) {
        *(.data .data.*)
        *(.sdata .sdata.*)
        . = ALIGN(4);
    } > RV_RAM

    .bss (NOLOAD) : ALIGN(4) {
        __rv_bss_start = .;
        /* The unwinder's data, which a task in user mode may read
         * (rv_rt_data). */
        __rv_urt_data = .;
        *libgcc.a:unwind-dw2.o(.bss .bss.* .sbss .sbss.*)
        __rv_urt_data_end = .;
        *(.bss .bss.*)
        *(.sbss .sbss.*)
        *(COMMON)
        . = ALIGN(4);
        __rv_bss_end = .;
    } > RV_RAM

    /DISCARD/ : { *(.comment) *(.riscv.attributes) *(.fini_array*) }
}
