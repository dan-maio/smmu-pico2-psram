---
title: "Core implementation of libtlb_smmu"
subtitle: "Page tables, VMA allocator, ARM/RISC-V trap emulation, MPU/PMP setup and shared memory"
date: "21 December 2026"
---


# Core implementation of libtlb_smmu

## What this folder contains

- `tlb_core.c` — 2-level page tables, per-core ASID Soft-TLB, SMP shootdown,
  clock/LRU replacement, frame/swap allocation and fast-tier policy.
- `tlb_vma.c` — virtual-memory-area allocator (`mmap`, guard pages, lookups).
- `tlb_emulate.c` / `tlb_emulate_rv.c` — Cortex-M33 Thumb-2 and Hazard3
  RV32I/C/A instruction emulators for trapped load/store/FP/atomic accesses.
- `tlb_mpu.c` / `tlb_pmp_rv.c` — ARMv8-M PMSAv8 MPU and RISC-V locked PMP
  trap-window installation.
- `tlb_shm.c` — POSIX-style named shared memory in the global 1 MB SHM
  window.
- `tlb_fault_m33.S` — Cortex-M33 fault entry/trampoline.
- `tlb_internal.h` — private structures, locks and helper prototypes. Core sources implement page tables/Soft-TLB/swap (`tlb_core.c`), VMA allocation (`tlb_vma.c`), ARM/RISC-V instruction emulation, MPU/PMP trap-window setup, SHM and the Cortex-M fault trampoline.

The current implementation files in this folder are `tlb_core.c`, `tlb_emulate.c`, `tlb_emulate_rv.c`, `tlb_fault_m33.S`, `tlb_internal.h`, `tlb_mpu.c`, `tlb_pmp_rv.c`, `tlb_shm.c`, `tlb_vma.c`. The files implement or expose parts of `libtlb_smmu`: page tables and Soft-TLB, VMA/SHM management, ARM/RISC-V trap emulation, MPU/PMP window programming, storage backends, flash writing and the portable code-VMEM core. The library is compiled into the kernel as an INTERFACE target so it shares the kernel's flags and linking model.

## Why it exists

Because fetches/loads to the virtual window raise hardware faults, each ISA
needs a careful trap entry, instruction decoder/emulator and page-table/TLB
update path. Per-core Soft-TLBs avoid a software page walk on hot accesses,
and zero-IPI shootdowns update both cores directly under a shared lock. Correctness depends on precise trap entry/emulation, lock ordering and direct cross-core shootdowns; keeping each mechanism isolated makes the hardware-specific complexity reviewable and testable.

RP2350 has no hardware MMU; virtual memory is created by trapping accesses with MPU/PMP and emulating them in software while maintaining per-core ASID TLBs and backing stores. Separating public headers, portable logic, ISA emulation, backends and platform ports keeps the complex invariants reviewable and host-testable.

## How to use it

This code is compiled into the kernel via the CMake INTERFACE target; do not
call private helpers from outside `src/`. When changing emulation, tables or
locking, run `tests/code-vmem` (for code-VMEM), the Linux host gate, and real
board `mux.py`/`test-shell.py` plus self-tests on both roots. Keep
`tlb_internal.h` invariants and comments accurate. Compile through the INTERFACE target only; when changing emulation/tables/locking, run host code-VMEM/fixtures and both-root board suites (`free`, frame check, VMEM/SHM/SMP apps) and update architecture docs.

Configure through `os_config.json`/CMake, run `make -C tests/code-vmem test` for portable code-VMEM logic, then the host portability gate and both-root board tests for real integration. Check `free`, frame-check counters, `flash check` and `code stats` output when touching paging, swap or code-VMEM, and keep architecture docs/maps synchronized.
