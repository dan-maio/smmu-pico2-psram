---
title: "RP2350 hardware and µOS++ ports"
subtitle: "Flash writer,ARM/RISC-V SMP lock/MPU/PMP ports and current-thread space binding"
date: "21 December 2026"
---


# RP2350 hardware and µOS++ ports

## What this folder contains

- `flash_rp2350.cpp` — RAM-resident QSPI flash writer: saves/restores QMI
  state, runs the ROM flash routines in an XIP-off transaction and returns
  through a boot-RAM stub.
- `rp2350_uos_smp.cpp` — ARM Cortex-M33 / µOS++ SMP port: SIO spinlock 31
  for the TLB lock, MPU trap-window install per core, current-thread address
  space lookup and CPU/SMP hooks.
- `rp2350_uos_smp_rv.cpp` — Hazard3 RISC-V / µOS++ SMP equivalent with PMP
  window install and RISC-V trap hook. The ports contain the RAM-resident flash writer and the ARM/RISC-V µOS++ SMP glue: SIO spin locks, MPU/PMP window setup, current-thread address-space lookup, cache barriers and fault hooks.

The current implementation files in this folder are `flash_rp2350.cpp`, `rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp`. The files implement or expose parts of `libtlb_smmu`: page tables and Soft-TLB, VMA/SHM management, ARM/RISC-V trap emulation, MPU/PMP window programming, storage backends, flash writing and the portable code-VMEM core. The library is compiled into the kernel as an INTERFACE target so it shares the kernel's flags and linking model.

## Why it exists

The portable MMU/code-VMEM cores must not contain register-address or RTOS
specifics. The ports own the hardware spin locks, MPU/PMP programming,
instruction-fault integration, cache barriers and flash XIP-off dance; they
also keep the kernel's µOS++ SMP integration in one place. These are the places where portable code meets RP2350 registers and µOS++ scheduling; keeping them isolated makes hardware assumptions explicit and prevents accidental calls into XIP flash or unsupported context switches.

RP2350 has no hardware MMU; virtual memory is created by trapping accesses with MPU/PMP and emulating them in software while maintaining per-core ASID TLBs and backing stores. Separating public headers, portable logic, ISA emulation, backends and platform ports keeps the complex invariants reviewable and host-testable.

## How to use it

CMake compiles the appropriate port for each root ISA. Implement new
`port.h` hooks here when adding a board feature, keeping critical-section
rules documented. Flash writes must execute from SRAM with Core 1 parked;
change them cautiously and rerun `flash check`, app-store/paged/overlay tests
and both-root board suites. CMake selects the port per root ISA; changes to flash/XIP-off code or MPU/PMP setup are high risk, so rerun `flash check`, paged/overlay/Flash-store tests and both-root board suites.

Configure through `os_config.json`/CMake, run `make -C tests/code-vmem test` for portable code-VMEM logic, then the host portability gate and both-root board tests for real integration. Check `free`, frame-check counters, `flash check` and `code stats` output when touching paging, swap or code-VMEM, and keep architecture docs/maps synchronized.
