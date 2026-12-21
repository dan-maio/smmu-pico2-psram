---
title: "RISC-V root linker script and µOS++ config"
subtitle: "Memory layout and harness configuration overrides for the RISC-V root"
date: "21 December 2026"
---


# RISC-V root linker script and µOS++ config

## What this folder contains

`unix_rv.ld` is the linker script for the RISC-V-root kernel: it lays out
Flash XIP, SRAM data/bss/stacks, the SRAM arena, top-reserve `arm_sup`
supervisor slot and mailbox, and the image-end checks. `include/cmsis-plus/
os-app-config.h` overrides µOS++ harness-suite memory/feature settings for
the RP2350 RISC-V board. This folder provides the RISC-V-root linker script and a µOS++ harness configuration override; together they define SRAM/Flash placement, top-reserve supervisor space and acceptable harness memory limits.

The current implementation files in this folder are `unix_rv.ld`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

The RISC-V root has a different top-of-SRAM reserve (ARM supervisor, 20 KB)
and different boot/heap needs than the ARM root. Keeping its linker script
and config include here keeps those hardware/profile constraints explicit and
separate from the common C++ kernel code. The RISC-V root has distinct supervisor/heap constraints, so its layout cannot simply reuse the ARM script; keeping overrides local makes board limits explicit while leaving shared sources unchanged.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

CMake selects the file for the `riscv` / `weact-riscv` presets automatically.
If you change SRAM layout, supervisor placement or heap limits, update the
linker script, `main.cpp`/generated config and the memory map documentation
together, then rebuild both RISC-V presets and rerun the board tests. CMake selects these files for RISC-V presets automatically; after layout/memory changes rebuild both RISC-V presets and verify the link assertions and board tests.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
