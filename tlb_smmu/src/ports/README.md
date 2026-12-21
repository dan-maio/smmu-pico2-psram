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
  window install and RISC-V trap hook.

## Why it exists

The portable MMU/code-VMEM cores must not contain register-address or RTOS
specifics. The ports own the hardware spin locks, MPU/PMP programming,
instruction-fault integration, cache barriers and flash XIP-off dance; they
also keep the kernel's µOS++ SMP integration in one place.

## How to use it

CMake compiles the appropriate port for each root ISA. Implement new
`port.h` hooks here when adding a board feature, keeping critical-section
rules documented. Flash writes must execute from SRAM with Core 1 parked;
change them cautiously and rerun `flash check`, app-store/paged/overlay tests
and both-root board suites.
