# libtlb_smmu as a µOS++-style INTERFACE library: its sources are compiled
# into the application that links tlb-smmu::tlb-smmu, with the application's
# flags, so every object is linked (the Makefiles' --whole-archive).
#
# The ISA comes from the toolchain (CMAKE_SYSTEM_PROCESSOR arm or riscv);
# the SD backend from SD_PIO_SDIO (top-level CMakeLists.txt).

add_library (tlb-smmu-interface INTERFACE EXCLUDE_FROM_ALL)

target_include_directories (tlb-smmu-interface INTERFACE "include")

target_sources (
  tlb-smmu-interface
  INTERFACE "src/tlb_core.c"
            "src/tlb_vma.c"
            "src/tlb_shm.c"
            "code_vmem.c" # outside src/: stays Flash XIP, not copied to SRAM
            "src/backends/backend_memory.c"
            "src/backends/backend_tiered.c"
            "src/ports/flash_rp2350.cpp"
)

if (CMAKE_SYSTEM_PROCESSOR STREQUAL "riscv")
  target_sources (
    tlb-smmu-interface
    INTERFACE "src/tlb_pmp_rv.c" "src/tlb_emulate_rv.c"
              "src/ports/rp2350_uos_smp_rv.cpp"
  )
else ()
  target_sources (
    tlb-smmu-interface
    INTERFACE "src/tlb_mpu.c" "src/tlb_emulate.c" "src/tlb_fault_m33.S"
              "src/ports/rp2350_uos_smp.cpp"
  )
endif ()

if (SD_PIO_SDIO)
  target_sources (tlb-smmu-interface INTERFACE "src/backends/backend_sdio_pio.cpp")
else ()
  target_sources (tlb-smmu-interface INTERFACE "src/backends/backend_sdcard.cpp")
endif ()

target_compile_definitions (
  tlb-smmu-interface INTERFACE "SD_SPI_MHZ=${SD_SPI_MHZ}"
                               "SD_PIO_SDIO=$<BOOL:${SD_PIO_SDIO}>"
)

add_library (tlb-smmu::tlb-smmu ALIAS tlb-smmu-interface)
