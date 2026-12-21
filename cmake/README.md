---
title: "CMake build system and generated configuration"
subtitle: "What/why/how for the CMake modules, config generators and toolchain files"
date: "21 December 2026"
---

# CMake build system and generated configuration

## What this folder contains

This folder is the glue that turns the same source tree into the four
supported firmware profiles (Pico 2 ARM/RISC-V and, in the no-PSRAM tree,
WeAct ARM/RISC-V; the PSRAM tree builds the RP2350-PiZero ARM/RISC-V
profiles). The key pieces are:

- `os-config.cmake` reads the selected `os_config.json` (or the WeAct JSON),
  validates every value and writes `build/<profile>/gen/os_config.h` plus
  CMake `CFG_*` variables.
- `board-rp2350-arm.cmake` and `board-rp2350-riscv.cmake` select the
  Cortex-M33 / Hazard3 µOS++ platform sources and board definitions.
- `guest-apps.cmake` builds the freestanding built-in `.elf` apps, `.lib`
  library files and the guest supervisor for the opposite ISA, then embeds
  them into the image.
- `seed-apps.py` turns those binaries into the C arrays in `seed_apps*.h`;
  `gen-uos-exports.py` builds the µOS++ symbol export table; and, in the
  no-PSRAM tree only, `gen-lib-loc.py` localizes support-archive symbols so
  `.lib` files export only their own globals.
- `toolchains/` holds the Arm and RISC-V GCC toolchain files.

## Why it exists

The kernel, apps and supervisors must be reproducible from one source without
hand-editing addresses or duplicating flag lists. All board-specific numbers
(SRAM arena, code arena, process slots, flash/app-store layout, default
stacks and heaps) live in the JSON profiles; CMake checks them early and
generates headers so C/C++ code never hard-codes a second copy.

## How to use it

Configure through a preset (`cmake --preset arm`, `riscv`, `weact-arm`,
`weact-riscv`) or through `./shell.sh`. Edit `os_config.json` /
`os_config-weact-rp2350.json` for resource changes rather than editing
generated files under `build/`. Re-run configure after changing a JSON or
CMake module; build outputs and generated headers are disposable under
`build/`.
