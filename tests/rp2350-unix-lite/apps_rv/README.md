---
title: "Built-in RISC-V PIC test apps"
subtitle: "Hazard3 versions of the hello, VMEM, SMP, SHM, headless and keyboard apps"
date: "21 December 2026"
---

# Built-in RISC-V PIC test apps

## What this folder contains

The RISC-V counterparts of the built-in apps in `../apps/`:
`hello_rv.c`, `vmem_rv.c`, `smpapp_rv.c`, `prod_rv.c`, `cons_rv.c`,
`quiet_rv.c` and `case_rv.c`. They share the same syscall ABI and, where
applicable, the same `ipc_ring.h` shared-memory ring protocol.

## Why it exists

They test RISC-V apps both natively on the RISC-V root and as guests on
Core 1 of the ARM root. Keeping separate source files makes the generated
`.ELF` names explicit while preserving identical behavioral checks across
ISAs.

## How to use it

CMake builds and embeds these alongside the ARM apps; `--all` seeds them on
the card. Run them from the shell (`exec hello-riscv.elf`, `spawn
prod-arm.elf cons-riscv.elf`, etc.) or through the board test suites. The
host tests compile matching portable variants under `host/` where supported.
