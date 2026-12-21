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
  no-PSRAM profiles.

## Why it exists

Virtual memory needs a backing store when the SRAM arena is full. Isolating
each medium behind `backend.h` keeps `tlb_core.c` independent of QMI/PSRAM,
SPI/PIO details and board pinouts, while allowing a fast tier plus a large
cold tier.

## How to use it

Generated configuration (`os_config.h`) and CMake options select the active
backend/tier (`TLB_SWAP_KIND`, `SD_PIO_SDIO`, PSRAM sizes). Backends are
called via the ops table in `include/tlb_smmu/backend.h`. When changing a
backend, verify `free`/swap counters, `SD err`/`Frame chk` output in the
shell and run the board suites; on no-PSRAM profiles the PSRAM tier is
compiled out/unused and tiered mode reduces to SD cold swap.
