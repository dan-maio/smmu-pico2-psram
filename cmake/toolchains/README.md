---
title: "Cross-compilation toolchain files"
subtitle: "Arm Cortex-M33 and Hazard3 RISC-V GCC toolchain definitions"
date: "21 December 2026"
---

# Cross-compilation toolchain files

## What this folder contains

`arm-none-eabi-gcc.cmake` and `riscv-none-elf-gcc.cmake` are the CMake
toolchain files for the two instruction sets used by the RP2350. They select
the bare-metal compilers, sysroots, flags and linker conventions; the
compilers themselves are provided by the project's `xpacks/.bin` (installed
by `xpm install` / `package.json`).

## Why it exists

Both Cortex-M33 and Hazard3 cores are built from the same CMake project, and
the image embeds apps and a supervisor for the opposite ISA. Keeping the
toolchain setup in dedicated files makes the root/guest cross-builds
predictable and keeps compiler flags out of the top-level build logic.

## How to use it

Presets and `shell.sh` pass `CMAKE_TOOLCHAIN_FILE` automatically. Keep
`xpacks/.bin` first on `PATH` when invoking CMake directly. If a new
compiler/ABI option is needed, change the relevant toolchain file or the
profile CMake modules, then rebuild and re-run the host and board gates.
These files are generated from the µOS++ template lineage; prefer project
CMake options over local edits when possible.
