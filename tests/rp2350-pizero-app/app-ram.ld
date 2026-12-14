/*
 * app-ram.ld - RAM-exec linker script for rp2350-pizero-app (RP2350B:
 * 16 MB flash @0x10000000, 520 KB SRAM @0x20000000).
 *
 * The code/data image is copied to SRAM at boot by the flash-resident stub;
 * the .asset section stays in flash and is demand-paged via the software MMU.
 */

ENTRY(_entry_point)

MEMORY {
    FLASH (rx)  : ORIGIN = 0x10000000, LENGTH = 16M
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 520K
}

SECTIONS {
    .stub : ALIGN(4) {
        KEEP(*(.vectors))
        KEEP(*(.embedded_block))
        *(.stub_code)
    } > FLASH

    .image : ALIGN(4) {
        __image_vma_start = .;
        *(.reset)
        *(.after_vectors)
        *(.text*)
        . = ALIGN(4);
        *(.sram_text)
        *(.sram_text*)
        *(.psram_ram)
        . = ALIGN(4);
        *(.rodata*)
        *(.srodata*)
        KEEP(*(.init))
        KEEP(*(.fini))
        . = ALIGN(4);
        KEEP(*(.gcc_except_table* .gnu.linkonce.gcc_except_table.*))
        . = ALIGN(4);
        *(.ARM.extab* .gnu.linkonce.armextab.*)
        . = ALIGN(4);
        __exidx_start = .;
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
        __exidx_end = .;
        . = ALIGN(4);
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array*))
        PROVIDE_HIDDEN(__preinit_array_end = .);
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array*))
        PROVIDE_HIDDEN(__init_array_end = .);
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array*))
        PROVIDE_HIDDEN(__fini_array_end = .);
        . = ALIGN(4);
        __data_start__ = .;
        *(.data*)
        *(.sdata*)
        . = ALIGN(4);
        __data_end__ = .;
        __image_vma_end = .;
    } > RAM AT> FLASH
    __etext = LOADADDR(.image) + (__data_start__ - __image_vma_start);
    __image_lma_start = LOADADDR(.image);
    __image_lma_end = LOADADDR(.image) + (__image_vma_end - __image_vma_start);

    .bss : ALIGN(4) {
        __bss_start__ = .;
        *(SORT_BY_ALIGNMENT(SORT_BY_NAME(.bss*)))
        *(COMMON)
        *(.sbss*)
        . = ALIGN(4);
        __bss_end__ = .;
    } > RAM

    .noinit (NOLOAD) : ALIGN(4) {
        *(.noinit)
        *(.noinit*)
        . = ALIGN(4);
    } > RAM

    .heap (NOLOAD) : ALIGN(8) {
        __end__ = .;
        end = __end__;
        PROVIDE(_end = __end__);
        __heap_start = .;
        _Heap_Begin = .;
        . += 0x4000;               /* 16 KB heap */
        __heap_limit = .;
        _Heap_Limit = .;
        __heap_end = .;
    } > RAM

    .stack (NOLOAD) : ALIGN(8) {
        . += 0x6000;               /* 24 KB main stack */
        __StackTop = .;
        __stack = __StackTop;
        __StackLimit = __StackTop - 0x6000;
    } > RAM

    .flash_end : ALIGN(4) {
        KEEP(*(.embedded_end_block))
    } > FLASH

    /* Read-only application asset pack, kept in flash. */
    .asset : ALIGN(4096) {
        KEEP(*(.asset))
    } > FLASH

    ASSERT(__data_end__ <= __bss_start__, "RAM regions overlap")
}
