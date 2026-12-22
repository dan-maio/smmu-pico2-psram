---
title: "libtlb_smmu — software MMU and Soft-TLB library"
subtitle: "Overview of the portable MMU/Soft-TLB core, public headers, backends and ports"
date: "21 December 2026"
---


# libtlb_smmu — software MMU and Soft-TLB library

## What this folder contains

`tlb_smmu` is the project's memory-management library. At this level: The library combines portable page-table/TLB logic, ISA-specific trap/emulation code, storage backends and RP2350/µOS++ ports; CMake exposes it as an INTERFACE target compiled with the kernel's flags.

- `CMakeLists.txt` defines the µOS++-style INTERFACE target that compiles
  the library sources into the kernel/application with the caller's flags.
- `include/tlb_smmu/` contains the public headers; `src/` contains the core
  implementation, backends and RP2350/µOS++ ports.

The current implementation file in this folder is `CMakeLists.txt`. The files implement or expose parts of `libtlb_smmu`: page tables and Soft-TLB, VMA/SHM management, ARM/RISC-V trap emulation, MPU/PMP window programming, storage backends and flash writing. The library is compiled into the kernel as an INTERFACE target so it shares the kernel's flags and linking model.

## Why it exists

RP2350 has no hardware MMU. `libtlb_smmu` emulates a Linux-like virtual
memory window using hardware MPU/PMP traps plus instruction emulation,
manages 4 KB pages with 2-level tables in PSRAM/SRAM, maintains per-core
ASID-tagged software TLBs, swaps pages to PSRAM and/or microSD, and provides
named shared memory and `mmap`/`vmalloc` APIs. Only data lives in virtual
memory; code runs from flash (XIP).

RP2350 has no hardware MMU; virtual memory is created by trapping accesses with MPU/PMP and emulating them in software while maintaining per-core ASID TLBs and backing stores. Separating public headers, portable logic, ISA emulation, backends and platform ports keeps the complex invariants reviewable and host-testable.

## How to use it

The kernel links this library through CMake (`tlb-smmu::tlb-smmu`) and
configures it via `os_config.json`/generated headers and `tlb_smmu/include/
tlb_smmu/uos_smp.h`. Run the host gate and board tests. See
`docs/TLB-SMMU-MIXT.md` and `docs/dynamic_design.md` for the full
architecture and invariants. Configure via JSON/CMake, then run host and board suites for integration; keep public headers, docs and memory-map tables consistent when changing limits or layout.

Configure through `os_config.json`/CMake, then run the host portability gate and both-root board tests for real integration. Check `free`, frame-check counters and `flash check` output when touching paging or swap, and keep architecture docs/maps synchronized.
