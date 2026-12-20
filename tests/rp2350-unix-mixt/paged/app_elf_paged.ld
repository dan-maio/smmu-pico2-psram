/*
 * app_elf_paged.ld - linker script for a code-VMEM paged app fixture.
 *
 * Same partial-link model as app_elf.ld, with two layout rules needed by
 * the prototype paged loader:
 *   - functions are page-aligned (built with -falign-functions=4096), so no
 *     Thumb-2 instruction crosses a 4 KB page boundary;
 *   - .rodata starts on a fresh 4 KB page after .text, so executable pages
 *     can be trap-stubbed while fixed read-only data remains resident.
 */
SECTIONS {
    .text : {
        *(.text.app_entry)
        *(.text .text.*)
    }
    .rodata ALIGN(4096) : {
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
