/*
 * app_elf.ld - linker script for .ELF apps, used with -r (a partial link;
 *              the output stays a relocatable object for the OS loader).
 *
 * C++ puts every inline function, vtable and template instance in its own
 * section (each with a relocation section and a COMDAT group). The loader
 * (SCL's scl::reloc) takes at most 48 sections, so this script merges them
 * into a few, whatever the size of the app. Link with
 *     -r -Wl,--force-group-allocation -T app_elf.ld
 * (--force-group-allocation dissolves the groups so their sections merge).
 */
SECTIONS {
    .text : {
        *(.text.app_entry)
        *(.text .text.*)
    }
    .rodata : {
        *(.rodata .rodata.*)
    }
    .ARM.extab : {
        *(.ARM.extab .ARM.extab.*)
    }
    .ARM.exidx : {
        *(.ARM.exidx .ARM.exidx.*)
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
    }
    .bss : {
        *(.bss .bss.*)
        *(COMMON)
    }
}
