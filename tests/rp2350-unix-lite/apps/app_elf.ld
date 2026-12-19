/*
 * app_elf.ld - linker script for .ELF apps, used with -r (a partial link;
 *              the output stays a relocatable object for the OS loader).
 *
 * C++ puts every inline function, vtable and template instance in its own
 * section (each with a relocation section and a COMDAT group). The loader
 * (SCL's scl::reloc) takes at most 64 sections, so this script merges them
 * into a few, whatever the size of the app. Link with
 *     -r -Wl,--force-group-allocation -T app_elf.ld
 * (--force-group-allocation dissolves the groups so their sections merge).
 *
 * The same script serves both ISAs: ARM apps have .ARM.extab / .ARM.exidx;
 * RISC-V apps may get small-data sections from libgcc (.srodata, .sdata,
 * .sbss), merged here into the normal ones, and .eh_frame, dropped (the
 * apps have no exceptions, and nothing in the app refers to it).
 */
SECTIONS {
    .text : {
        *(.text.app_entry)
        *(.text .text.*)
    }
    .rodata : {
        *(.rodata .rodata.*)
        *(.srodata .srodata.*)
    }
    .ARM.extab : {
        *(.ARM.extab .ARM.extab.*)
    }
    .ARM.exidx : {
        *(.ARM.exidx .ARM.exidx.*)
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
    /DISCARD/ : {
        *(.eh_frame)
    }
}
