/*
 * unix.ld - Flash-XIP linker script for rp2350-unix-lite (Option 3: Native
 *           250 MHz Dual-Core µOS++ IIIe SMP + libtlb_smmu + FAT32 + PIC).
 */

ENTRY(_entry_point)

MEMORY {
    FLASH (rx)  : ORIGIN = 0x10000000, LENGTH = 16M
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 504K /* top 16K reserved for RV32 Core 1 supervisor @ 0x2007E000 */
    VRAM  (rw)  : ORIGIN = 0x60000000, LENGTH = 256M
}

SECTIONS {
    .text : ALIGN(4) {
        KEEP(*(.vectors))
        KEEP(*(.embedded_block))
        *(.reset)
        *(EXCLUDE_FILE(*/tlb_smmu/src/*) .after_vectors)
        *(EXCLUDE_FILE(*/tlb_smmu/src/*) .text*)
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
    } > FLASH

    .preinit_array : ALIGN(4) {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array*))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } > FLASH

    .init_array : ALIGN(4) {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array*))
        PROVIDE_HIDDEN(__init_array_end = .);
    } > FLASH

    .fini_array : ALIGN(4) {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT(.fini_array.*)))
        KEEP(*(.fini_array*))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } > FLASH

    .data : ALIGN(4) {
        __data_start__ = .;
        *(.data*)
        *(.sdata*)
        . = ALIGN(4);
        *(.sram_text)
        *(.sram_text*)
        *(.psram_ram)
        */tlb_smmu/src/*(.after_vectors .after_vectors.*)
        */tlb_smmu/src/*(.text .text.*)
        . = ALIGN(4);
        __data_end__ = .;
    } > RAM AT> FLASH
    __etext = LOADADDR(.data);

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
        . += 0x8000; /* 32 KB: the main thread's stack is 16 KB (CMake) */
        __heap_limit = .;
        _Heap_Limit = .;
        __heap_end = .;
    } > RAM

    .stack (NOLOAD) : ALIGN(8) {
        . += 0x2000;
        __StackTop = .;
        __stack = __StackTop;
        __StackLimit = __StackTop - 0x2000;
    } > RAM

    .vram_data : ALIGN(4096) {
        __vram_data_start__ = .;
        *(.vram_data .vram_data.*)
        . = ALIGN(4096);
        __vram_data_end__ = .;
    } > VRAM AT> FLASH
    __vram_data_load__ = LOADADDR(.vram_data);

    .vram_bss (NOLOAD) : ALIGN(4096) {
        __vram_bss_start__ = .;
        *(.vram_bss .vram_bss.*)
        . = ALIGN(4096);
        __vram_bss_end__ = .;
    } > VRAM

    .flash_end : ALIGN(4) {
        KEEP(*(.embedded_end_block))
        __flash_image_end = .;   /* end of what OpenOCD programs ('free') */
    } > FLASH
    ASSERT(__flash_image_end <= __os_app_store_base,
           "the kernel image runs into the app store: raise app_store_base in os_config.json")

    ASSERT(__data_end__ <= __bss_start__, "RAM regions overlap")
}
