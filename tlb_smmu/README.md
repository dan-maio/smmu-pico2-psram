---
title: "libtlb_smmu — software MMU, Soft-TLB and code-VMEM library"
subtitle: "Overview of the portable MMU/Soft-TLB core, public headers, backends, ports and code-VMEM"
date: "21 December 2026"
---

# libtlb_smmu — software MMU, Soft-TLB and code-VMEM library

## What this folder contains

`tlb_smmu` is the project's memory-management library. At this level:

- `CMakeLists.txt` defines the µOS++-style INTERFACE target that compiles
  the library sources into the kernel/application with the caller's flags.
- `code_vmem.c` implements the portable executable code arena core: dynamic
  owner spans, trap-stub pages, page-in state machine, pinning/LRU eviction,
  CRC verification and Level-2A overlay remapping. Its host test is in
  `tests/code-vmem/`.
- `include/tlb_smmu/` contains the public headers; `src/` contains the core
  implementation, backends and RP2350/µOS++ ports.

## Why it exists

RP2350 has no hardware MMU. `libtlb_smmu` emulates a Linux-like virtual
memory window using hardware MPU/PMP traps plus instruction emulation,
manages 4 KB pages with 2-level tables in PSRAM/SRAM, maintains per-core
ASID-tagged software TLBs, swaps pages to PSRAM and/or microSD, and provides
named shared memory and `mmap`/`vmalloc` APIs. The code-VMEM core extends
the same model to executable code demand-paging/overlays.

## How to use it

The kernel links this library through CMake (`tlb-smmu::tlb-smmu`) and
configures it via `os_config.json`/generated headers and `tlb_smmu/include/
tlb_smmu/uos_smp.h`. Run `make -C tests/code-vmem test` for the portable
core, then the host gate and board tests. See `docs/TLB-SMMU-MIXT.md`,
`docs/dynamic_design.md` and `docs/code_vmem_plain_english.md` for the full
architecture and invariants.
