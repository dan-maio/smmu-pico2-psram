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
applicable, the same `ipc_ring.h` shared-memory ring protocol. Each RISC-V app mirrors the ARM counterpart with the same workload and checks, allowing direct comparison of native RISC-V execution and guest execution under `rv_sup` on the ARM root.

The current implementation files in this folder are `case_rv.c`, `cons_rv.c`, `hello_rv.c`, `prod_rv.c`, `quiet_rv.c`, `smpapp_rv.c`, `vmem_rv.c`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

They test RISC-V apps both natively on the RISC-V root and as guests on
Core 1 of the ARM root. Keeping separate source files makes the generated
`.ELF` names explicit while preserving identical behavioral checks across
ISAs. Having parallel ARM/RISC-V app sources makes ISA-specific compiler/ABI differences explicit, while shared protocols such as `ipc_ring.h` prove cross-ISA shared memory and RPC forwarding.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

CMake builds and embeds these alongside the ARM apps; `--all` seeds them on
the card. Run them from the shell (`exec hello-riscv.elf`, `spawn
prod-arm.elf cons-riscv.elf`, etc.) or through the board test suites. The
host tests compile matching portable variants under `host/` where supported. Build via the image/CMake flow, seed with `--all`, and run the same shell/self-test commands; update both ISAs together when a protocol or syscall changes.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
