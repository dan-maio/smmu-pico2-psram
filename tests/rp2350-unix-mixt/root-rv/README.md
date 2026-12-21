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
the RP2350 RISC-V board.

## Why it exists

The RISC-V root has a different top-of-SRAM reserve (ARM supervisor, 20 KB)
and different boot/heap needs than the ARM root. Keeping its linker script
and config include here keeps those hardware/profile constraints explicit and
separate from the common C++ kernel code.

## How to use it

CMake selects the file for the `riscv` / `weact-riscv` presets automatically.
If you change SRAM layout, supervisor placement or heap limits, update the
linker script, `main.cpp`/generated config and the memory map documentation
together, then rebuild both RISC-V presets and rerun the board tests.
