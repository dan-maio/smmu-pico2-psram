/*
 * unix_rv.ld - RP2350B Hazard3 RISC-V Root Kernel linker script (Option 1C).
 *
 *   FLASH  0x10000000 (16M)  : RISC-V IMAGE_DEF + kernel text/rodata
 *   RAM    0x20000000 (488K) : .psram_ram + hot libtlb_smmu (the tlb_smmu/src objects) + .data +
 *                              .bss + stacks + heap
 *   RSVD   0x2007A000 (24K)  : ARM Cortex-M33 Core 1 guest supervisor (20 KB, with
 *                              the C++ runtime of ARM guest apps) +
 *                              shared 0x2007F000 RPC mailbox (1 KB) + stack (3 KB)
 *   VRAM   0x60000000 (256M) : .vram_data / .vram_bss (0 B SRAM at boot!)
 */

OUTPUT_ARCH(riscv)
ENTRY(_start)

MEMORY
{
  FLASH (rx)  : ORIGIN = 0x10000000, LENGTH = 16M
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 488K
  VRAM  (rw)  : ORIGIN = 0x60000000, LENGTH = 256M
}

__irq_stack_size  = 8K;
__boot_stack_size = 8K;

SECTIONS
{
  .text : ALIGN(4)
  {
    KEEP(*(.embedded_block))
    . = ALIGN(64);
    KEEP(*(.text.entry))
    *(.text.secondary)
    /* µOS++'s code, and the OS's code that apps reach through it: an app in
     * U-mode may not run it (PMP entry 1, tlb_pmp_rv.c: the flash up to
     * __uos_gated_end, a power of two, padded); a call into it traps and
     * the OS makes the call (user_mode.hpp). */
    . = ALIGN(32);
    __uos_gated_start = .;
    *micro-os-plus-iii/src/rtos/*(.text .text.*)
    *micro-os-plus-iii/src/libcpp/*(.text .text.*)
    *micro-os-plus-iii/src/memory/*(.text .text.*)
    *micro-os-plus-iii/src/utils/*(.text .text.*)
    *(.text.uos_gated .text.uos_gated.*)
    /* µOS++'s inline functions, wherever the kept copy comes from. */
    *(EXCLUDE_FILE(*/tlb_smmu/src/* */src/trap.*) .text._ZN2os4rtos* EXCLUDE_FILE(*/tlb_smmu/src/* */src/trap.*) .text._ZNK2os4rtos*)
    *(EXCLUDE_FILE(*/tlb_smmu/src/* */src/trap.*) .text._ZN2os4estd* EXCLUDE_FILE(*/tlb_smmu/src/* */src/trap.*) .text._ZNK2os4estd*)
    *(EXCLUDE_FILE(*/tlb_smmu/src/* */src/trap.*) .text._ZN2os5utils* EXCLUDE_FILE(*/tlb_smmu/src/* */src/trap.*) .text._ZNK2os5utils*)
    *(EXCLUDE_FILE(*/tlb_smmu/src/* */src/trap.*) .text.os_*)
    . = ALIGN(1 << LOG2CEIL(ABSOLUTE(.) - ORIGIN(FLASH)));
    __uos_gated_end = .;
    *(EXCLUDE_FILE(*/tlb_smmu/src/* */src/trap.*) .text EXCLUDE_FILE(*/tlb_smmu/src/* */src/trap.*) .text.*)
    */src/trap.*(.text .text._* .text.riscv_board_*)
    /* Run once, at boot: not worth SRAM. */
    */tlb_smmu/src/*(.text.tlb_uos_smp_init .text.tlb_sd_init)
    *(.gnu.linkonce.t.*)
  } > FLASH

  .rodata : ALIGN(16)
  {
    *(.rodata .rodata.*)
    *(.srodata .srodata.*)
    *(.gnu.linkonce.r.*)
  } > FLASH

  .preinit_array : ALIGN(8)
  {
    PROVIDE_HIDDEN(__preinit_array_start = .);
    KEEP(*(.preinit_array))
    PROVIDE_HIDDEN(__preinit_array_end = .);
  } > FLASH

  .init_array : ALIGN(8)
  {
    PROVIDE_HIDDEN(__init_array_start = .);
    KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
    KEEP(*(.init_array))
    PROVIDE_HIDDEN(__init_array_end = .);
  } > FLASH

  .fini_array : ALIGN(8)
  {
    PROVIDE_HIDDEN(__fini_array_start = .);
    KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
    KEEP(*(.fini_array))
    PROVIDE_HIDDEN(__fini_array_end = .);
  } > FLASH

  /* The kernel's unwind tables (libsupc++, libgcc's unwinder): registered
   * at boot, so a C++ exception of a native app can leave __cxa_throw. */
  .eh_frame : ALIGN(8)
  {
    __eh_frame_start = .;
    KEEP(*(.eh_frame))
    LONG(0) /* the end of the tables (what crtend.o gives) */
  } > FLASH

  /* Copied to SRAM before .data by riscv_board_initialize_memory() (psram.cpp). */
  .psram_ram : ALIGN(8)
  {
    __psram_ram_start = .;
    KEEP(*(.psram_ram))
    . = ALIGN(8);
    *(.data.amo)
    *(.bss.amo)
    . = ALIGN(4);
    __psram_ram_end = .;
  } > RAM AT > FLASH
  __psram_ram_load = LOADADDR(.psram_ram);

  .noinit (NOLOAD) : ALIGN(4)
  {
    *(.noinit .noinit.*)
    . = ALIGN(4);
  } > RAM

  /* Place the libtlb_smmu (the tlb_smmu/src objects) hot Soft-TLB/trap engine in zero-wait-state SRAM! */
  .data : ALIGN(16)
  {
    __data_start = .;
    */tlb_smmu/src/*(.text .text.*)
    /* The kernel's trap entry and dispatcher (trap.S, trap.cpp): each access
     * in the window goes through them. From flash they and the app's code
     * fight for the 16 KB XIP cache: bigcpp took up to 5 times as long. */
    */src/trap.*(.text.trap .text.riscv_trap_dispatch)
    /* The unwinder's data, which an app in U-mode may read: the unwinder
     * runs in its thread (user_mode.hpp). */
    . = ALIGN(4);
    __user_os_data_start = .;
    *libgcc.a:unwind-dw2.o(.data .data.* .sdata .sdata.* .bss .bss.* .sbss .sbss.*)
    . = ALIGN(4);
    __user_os_data_end = .;
    *(.data .data.*)
    *(.gnu.linkonce.d.*)
    . = ALIGN(8);
    PROVIDE(__global_pointer$ = . + 0x800);
    *(.sdata .sdata.*)
    *(.gnu.linkonce.s.*)
    . = ALIGN(8);
    __data_end = .;
  } > RAM AT > FLASH
  __data_load = LOADADDR(.data);

  .bss (NOLOAD) : ALIGN(16)
  {
    __bss_start = .;
    *(.sbss .sbss.*)
    *(.gnu.linkonce.sb.*)
    *(.bss .bss.*)
    *(.gnu.linkonce.b.*)
    *(COMMON)
    . = ALIGN(16);
    __bss_end = .;
  } > RAM

  .irq_stack (NOLOAD) : ALIGN(16)
  {
    __irq_stack_bottom = .;
    . += __irq_stack_size;
    __irq_stack_top = .;
  } > RAM

  .boot_stack (NOLOAD) : ALIGN(16)
  {
    __stack_bottom = .;
    . += __boot_stack_size;
    __stack_top = .;
  } > RAM

  .heap (NOLOAD) : ALIGN(16)
  {
    _Heap_Begin = .;
  } > RAM
  _Heap_Limit = ORIGIN(RAM) + LENGTH(RAM);
  end = _Heap_Begin;
  /* The heap is what is left of RAM (49,456 B on the PiZero, 28 December
   * 2026). Its peak use over the whole --all self-test is 48,748 B on the
   * PiZero (the self-test prints "OS heap: peak ..."): the threads' stacks,
   * 2 KB at least each on RISC-V. Below the peak the boot stops with
   * bad_alloc. Keep 48 KB, the peak and a little (os_config.json: max_procs,
   * app_image_kb, the stacks, frames_kb, sram_pool_kb_riscv). */
  ASSERT(_Heap_Begin + 48K <= _Heap_Limit,
         "RISC-V root: less than 48 KB of heap left (the boot needs about 48 KB, then stops with bad_alloc): lower max_procs / app_image_kb / stacks / frames_kb / sram_pool_kb_riscv in os_config.json")

  /* Virtual memory sections in 256 MB trap window (auto-mapped by tlb_uos_smp_init). */
  .vram_data : ALIGN(4096)
  {
    __vram_data_start__ = .;
    *(.vram_data .vram_data.*)
    . = ALIGN(4096);
    __vram_data_end__ = .;
  } > VRAM AT > FLASH
  /* End of what OpenOCD programs (the last section loaded from flash): 'free'. */
  __flash_image_end = SIZEOF(.vram_data) ? LOADADDR(.vram_data) + SIZEOF(.vram_data)
                                          : LOADADDR(.data) + SIZEOF(.data);
  ASSERT(__flash_image_end <= __os_app_store_base,
         "the kernel image runs into the app store: raise app_store_base in os_config.json")
  __vram_data_load__ = LOADADDR(.vram_data);

  .vram_bss (NOLOAD) : ALIGN(4096)
  {
    __vram_bss_start__ = .;
    *(.vram_bss .vram_bss.*)
    . = ALIGN(4096);
    __vram_bss_end__ = .;
  } > VRAM
}
