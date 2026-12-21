---
title: "Public include directory for libtlb_smmu"
subtitle: "Directory boundary between public MMU headers and internal sources"
date: "21 December 2026"
---


# Public include directory for libtlb_smmu

## What this folder contains

This parent directory groups the public headers under `tlb_smmu/`. Code
outside the library should include `<tlb_smmu/tlb_smmu.h>`,
`<tlb_smmu/code_vmem.h>`, etc. rather than reaching into `src/`. This parent directory marks the public include boundary: all external users include headers through `<tlb_smmu/...>`, while implementation internals remain under `src/`.

There are no direct code files at this level; the code lives in the subfolders and their READMEs describe each responsibility. The files implement or expose parts of `libtlb_smmu`: page tables and Soft-TLB, VMA/SHM management, ARM/RISC-V trap emulation, MPU/PMP window programming, storage backends, flash writing and the portable code-VMEM core. The library is compiled into the kernel as an INTERFACE target so it shares the kernel's flags and linking model.

## Why it exists

Keeping a clean public header boundary lets the kernel, backends, tests and
ports share the same API definitions while `src/` retains private structures
and helper prototypes in `tlb_internal.h`. A clean boundary prevents kernel/port/backend code from depending on private structs and makes the portable core easy to compile in host tests and reuse in other ports.

RP2350 has no hardware MMU; virtual memory is created by trapping accesses with MPU/PMP and emulating them in software while maintaining per-core ASID TLBs and backing stores. Separating public headers, portable logic, ISA emulation, backends and platform ports keeps the complex invariants reviewable and host-testable.

## How to use it

Add headers here only when they are part of the public integration surface;
keep implementation details private. See the `tlb_smmu/` subfolder README
for the individual header roles. Add public API declarations under the `tlb_smmu/` subfolder, include them by public name, and keep private helpers in `tlb_internal.h`.

Configure through `os_config.json`/CMake, run `make -C tests/code-vmem test` for portable code-VMEM logic, then the host portability gate and both-root board tests for real integration. Check `free`, frame-check counters, `flash check` and `code stats` output when touching paging, swap or code-VMEM, and keep architecture docs/maps synchronized.
