---
title: "Public libtlb_smmu headers"
subtitle: "MMU/Soft-TLB API, backends, ports, µOS++ integration, POSIX facade and code-VMEM"
date: "21 December 2026"
---

# Public libtlb_smmu headers

## What this folder contains

- `tlb_smmu.h` — core software-MMU API: address spaces, 2-level page tables,
  Soft-TLB, map/unmap/protect, swap and frame metadata.
- `port.h` — platform/RTOS hooks (port lock, current space, MPU/PMP install,
  CPU helpers) implemented by `src/ports/`.
- `uos_smp.h` — RP2350 + µOS++ SMP integration config/entry points (spinlock
  choice, swap kind/limits, automatic per-thread space binding).
- `backend.h` — storage/swap backend abstraction and built-in backend APIs.
- `posix.h` — Linux-style `mmap`/`munmap`/`mprotect`/`vmalloc` facade on top
  of `tlb_smmu`.
- `flash_rp2350.h` — RAM-resident QSPI flash writer interface used by the
  app store/flash cache.
- `code_vmem.h` — portable executable code arena/demand-paging core API
  (`code_page_t`, callbacks, faults, eviction, overlay remap).

## Why it exists

These headers define the contracts between the kernel, hardware ports,
backends and host tests. Keeping them free of private implementation details
makes the core portable and lets `tests/code-vmem` compile against the same
API as the firmware.

## How to use it

Include the narrowest header you need from kernel/port/backend code. Add new
public entry points here with clear documentation of locking, ownership and
error returns; put private helpers in `../src/tlb_internal.h`. When changing
ABIs or struct layouts, update host tests and board integration together.
