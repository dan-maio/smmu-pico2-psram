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
- `tlb_internal.h` — private structures, locks and helper prototypes.

## Why it exists

Because fetches/loads to the virtual window raise hardware faults, each ISA
needs a careful trap entry, instruction decoder/emulator and page-table/TLB
update path. Per-core Soft-TLBs avoid a software page walk on hot accesses,
and zero-IPI shootdowns update both cores directly under a shared lock.

## How to use it

This code is compiled into the kernel via the CMake INTERFACE target; do not
call private helpers from outside `src/`. When changing emulation, tables or
locking, run `tests/code-vmem` (for code-VMEM), the Linux host gate, and real
board `mux.py`/`test-shell.py` plus self-tests on both roots. Keep
`tlb_internal.h` invariants and comments accurate.
