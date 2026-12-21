---
title: "Whole-app SRAM execution fixture (`insram`)"
subtitle: "Tests UNIX_CODE_IN_SRAM placement and absence of flash/PSRAM code caching"
date: "21 December 2026"
---


# Whole-app SRAM execution fixture (`insram`)

## What this folder contains

`insram.c` declares `.flags = UNIX_CODE_IN_SRAM`, so `exec` loads the whole
app into one block of the SRAM process pool instead of the flash code cache
or PSRAM fallback area. The app checks that its code/globals are in SRAM,
runs a small computation and reports failures. `Makefile` builds it. The fixture opts into whole-app SRAM execution and checks that both code and globals really reside in the process pool block rather than the Flash cache or fallback PSRAM area.

The current implementation files in this folder are `Makefile`, `insram.c`. The sources are fixture applications built as relocatable ELF apps (or standalone pushed apps) and exercised either on board through the shell/self-test or on Linux through the host shim. Each fixture defines `main()` or `app_entry` and reports failures through deterministic output and/or exit codes.

## Why it exists

Some apps are latency-sensitive or must avoid flash cache/PSRAM. This
fixture verifies the loader branch that reserves a whole pool block, copies
and links there, and skips cache insertion. It validates the fallback/non-cached loader mode used by latency-sensitive apps and no-PSRAM profiles, including the pool sizing/placement rules that differ from normal cached apps.

Isolated app fixtures let loader, runtime, MMU/swap, SMP and code-VMEM features be tested without making the kernel test code huge. Deterministic workloads and generated large fixtures cover both ordinary and edge-case sizes while keeping the test markers stable for automation and documentation.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/insram` (or use the built-in
copy). On board run `exec insram-arm.elf` / `insram-riscv.elf`; the boot
self-test also checks it. On Linux the host test exercises the portable
address-window checks. Build/seed the ELF and run it on both roots; host tests cover portable address-window checks, while board output confirms the actual SRAM placement.

Build with the folder Makefile or the image CMake flow, then run via `exec`/`spawn` on the relevant root (and as a guest where applicable), or through `./shell.sh --root arm|riscv --test` with the fixture seeded. After code/runtime changes, rerun the host gate and both board roots; update expected markers/counts only when behavior changes intentionally.
