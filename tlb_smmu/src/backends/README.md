---
title: "Storage and swap backends"
subtitle: "Memory/PSRAM, SPI SD, PIO SDIO and tiered PSRAM+SD swap implementations"
date: "21 December 2026"
---


# Storage and swap backends

## What this folder contains

- `backend_memory.c` — direct memory/PSRAM backend for fast swap storage.
- `backend_sdcard.cpp` — raw microSD swap backend over SPI1 (partition 2
  discovered from the MBR), with bounded sector I/O and error counters.
- `backend_sdio_pio.cpp` — opt-in PIO 4-bit SDIO backend for higher SD
  throughput (Waveshare RP2350-PiZero pinout).
- `backend_tiered.c` — two-tier backend that prefers the PSRAM fast tier and
  spills to microSD when it is full; automatically falls back to SD-only on
  no-PSRAM profiles. Backends implement the storage abstraction for direct memory/PSRAM, SPI microSD raw swap, optional PIO 4-bit SDIO and the tiered PSRAM-fast/SD-cold policy with automatic SD-only fallback.

The current implementation files in this folder are `backend_memory.c`, `backend_sdcard.cpp`, `backend_sdio_pio.cpp`, `backend_tiered.c`. The files implement or expose parts of `libtlb_smmu`: page tables and Soft-TLB, VMA/SHM management, ARM/RISC-V trap emulation, MPU/PMP window programming, storage backends, flash writing and the portable code-VMEM core. The library is compiled into the kernel as an INTERFACE target so it shares the kernel's flags and linking model.

## Why it exists

Virtual memory needs a backing store when the SRAM arena is full. Isolating
each medium behind `backend.h` keeps `tlb_core.c` independent of QMI/PSRAM,
SPI/PIO details and board pinouts, while allowing a fast tier plus a large
cold tier. Page eviction must remain correct and measurable across very different media; isolating backends keeps the page replacement/TLB core unaware of QMI, SPI/PIO or card layout details.

RP2350 has no hardware MMU; virtual memory is created by trapping accesses with MPU/PMP and emulating them in software while maintaining per-core ASID TLBs and backing stores. Separating public headers, portable logic, ISA emulation, backends and platform ports keeps the complex invariants reviewable and host-testable.

## How to use it

Generated configuration (`os_config.h`) and CMake options select the active
backend/tier (`TLB_SWAP_KIND`, `SD_PIO_SDIO`, PSRAM sizes). Backends are
called via the ops table in `include/tlb_smmu/backend.h`. When changing a
backend, verify `free`/swap counters, `SD err`/`Frame chk` output in the
shell and run the board suites; on no-PSRAM profiles the PSRAM tier is
compiled out/unused and tiered mode reduces to SD cold swap. Select behavior through generated config and CMake options, and validate via `free`/swap/error counters plus board tests; remember no-PSRAM profiles compile out/ignore the PSRAM tier and run SD-only cold swap.

Configure through `os_config.json`/CMake, run `make -C tests/code-vmem test` for portable code-VMEM logic, then the host portability gate and both-root board tests for real integration. Check `free`, frame-check counters, `flash check` and `code stats` output when touching paging, swap or code-VMEM, and keep architecture docs/maps synchronized.
