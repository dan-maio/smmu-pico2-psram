---
title: "libtlb_smmu — software MMU, Soft-TLB and code-VMEM library"
subtitle: "Overview of the portable MMU/Soft-TLB core, public headers, backends, ports and code-VMEM"
date: "21 December 2026"
---


# libtlb_smmu — software MMU, Soft-TLB and code-VMEM library

## What this folder contains

`tlb_smmu` is the project's memory-management library. At this level: The library combines portable page-table/TLB/code-arena logic, ISA-specific trap/emulation code, storage backends and RP2350/µOS++ ports; CMake exposes it as an INTERFACE target compiled with the kernel's flags.

- `CMakeLists.txt` defines the µOS++-style INTERFACE target that compiles
  the library sources into the kernel/application with the caller's flags.
- `code_vmem.c` implements the portable executable code arena core: dynamic
  owner spans, trap-stub pages, page-in state machine, pinning/LRU eviction,
  CRC verification and Level-2A overlay remapping. Its host test is in
  `tests/code-vmem/`.
- `include/tlb_smmu/` contains the public headers; `src/` contains the core
  implementation, backends and RP2350/µOS++ ports.

The current implementation files in this folder are `CMakeLists.txt`, `code_vmem.c`. The files implement or expose parts of `libtlb_smmu`: page tables and Soft-TLB, VMA/SHM management, ARM/RISC-V trap emulation, MPU/PMP window programming, storage backends, flash writing and the portable code-VMEM core. The library is compiled into the kernel as an INTERFACE target so it shares the kernel's flags and linking model.

## Why it exists

RP2350 has no hardware MMU. `libtlb_smmu` emulates a Linux-like virtual
memory window using hardware MPU/PMP traps plus instruction emulation,
manages 4 KB pages with 2-level tables in PSRAM/SRAM, maintains per-core
ASID-tagged software TLBs, swaps pages to PSRAM and/or microSD, and provides
named shared memory and `mmap`/`vmalloc` APIs. The code-VMEM core extends
the same model to executable code demand-paging/overlays. Because the RP2350 has no hardware MMU, the OS emulates virtual memory with trapped accesses, software page tables/TLBs and backing stores; code-VMEM reuses the same infrastructure for executable pages and overlays.

RP2350 has no hardware MMU; virtual memory is created by trapping accesses with MPU/PMP and emulating them in software while maintaining per-core ASID TLBs and backing stores. Separating public headers, portable logic, ISA emulation, backends and platform ports keeps the complex invariants reviewable and host-testable.

## How to use it

The kernel links this library through CMake (`tlb-smmu::tlb-smmu`) and
configures it via `os_config.json`/generated headers and `tlb_smmu/include/
tlb_smmu/uos_smp.h`. Run `make -C tests/code-vmem test` for the portable
core, then the host gate and board tests. See `docs/TLB-SMMU-MIXT.md`,
`docs/dynamic_design.md` and `docs/code_vmem_plain_english.md` for the full
architecture and invariants. Configure via JSON/CMake, run `make -C tests/code-vmem test` for portable logic, then host and board suites for integration; keep public headers, docs and memory-map tables consistent when changing limits or layout.

Configure through `os_config.json`/CMake, run `make -C tests/code-vmem test` for portable code-VMEM logic, then the host portability gate and both-root board tests for real integration. Check `free`, frame-check counters, `flash check` and `code stats` output when touching paging, swap or code-VMEM, and keep architecture docs/maps synchronized.
