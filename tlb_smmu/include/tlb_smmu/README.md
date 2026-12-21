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
  (`code_page_t`, callbacks, faults, eviction, overlay remap). The public headers define separate contracts for core MMU/Soft-TLB operations, platform/port hooks, µOS++ SMP integration, storage/swap backends, POSIX-style allocation, flash writing and code-VMEM.

The current implementation files in this folder are `backend.h`, `code_vmem.h`, `flash_rp2350.h`, `port.h`, `posix.h`, `tlb_smmu.h`, `uos_smp.h`. The files implement or expose parts of `libtlb_smmu`: page tables and Soft-TLB, VMA/SHM management, ARM/RISC-V trap emulation, MPU/PMP window programming, storage backends, flash writing and the portable code-VMEM core. The library is compiled into the kernel as an INTERFACE target so it shares the kernel's flags and linking model.

## Why it exists

These headers define the contracts between the kernel, hardware ports,
backends and host tests. Keeping them free of private implementation details
makes the core portable and lets `tests/code-vmem` compile against the same
API as the firmware. Splitting contracts by responsibility keeps dependencies explicit: backends implement `backend.h`, ports implement `port.h`, and host/core tests can link against `code_vmem.h` without pulling in RP2350 headers.

RP2350 has no hardware MMU; virtual memory is created by trapping accesses with MPU/PMP and emulating them in software while maintaining per-core ASID TLBs and backing stores. Separating public headers, portable logic, ISA emulation, backends and platform ports keeps the complex invariants reviewable and host-testable.

## How to use it

Include the narrowest header you need from kernel/port/backend code. Add new
public entry points here with clear documentation of locking, ownership and
error returns; put private helpers in `../src/tlb_internal.h`. When changing
ABIs or struct layouts, update host tests and board integration together. Prefer the narrowest header in callers, document locking/ownership/error behavior for new entry points, and update host tests and kernel/port implementations in lockstep with interface changes.

Configure through `os_config.json`/CMake, run `make -C tests/code-vmem test` for portable code-VMEM logic, then the host portability gate and both-root board tests for real integration. Check `free`, frame-check counters, `flash check` and `code stats` output when touching paging, swap or code-VMEM, and keep architecture docs/maps synchronized.
