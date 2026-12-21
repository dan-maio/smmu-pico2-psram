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
profiles). The key pieces are: The module is the build-time authority for profile constants, app/library embedding, export-table generation and toolchain selection; it does not implement runtime behavior, but it decides exactly which sources and generated headers reach the compiler.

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

The current implementation files in this folder are `board-rp2350-arm.cmake`, `board-rp2350-riscv.cmake`, `gen-uos-exports.py`, `guest-apps.cmake`, `os-config.cmake`, `seed-apps.py`. These are host-side build, documentation and provisioning helpers rather than code linked into the RP2350 firmware. They run during configure/build, documentation generation or card preparation, so a change here can affect every image or rendered page even though it never appears in a symbol table.

## Why it exists

The kernel, apps and supervisors must be reproducible from one source without
hand-editing addresses or duplicating flag lists. All board-specific numbers
(SRAM arena, code arena, process slots, flash/app-store layout, default
stacks and heaps) live in the JSON profiles; CMake checks them early and
generates headers so C/C++ code never hard-codes a second copy. Centralising validation here prevents arithmetic or alignment mistakes in SRAM/PSRAM/flash partitions from becoming hard-to-debug runtime failures, and makes the Pico 2, WeAct and PSRAM profiles differ only by data rather than parallel build scripts.

Keeping generation and validation in scripts avoids duplicating constants and flag lists across profiles and keeps printable documentation reproducible. Failures should surface early at configure/build time or regenerated figures, not as a silently mismatched header or stale PDF.

## How to use it

Configure through a preset (`cmake --preset arm`, `riscv`, `weact-arm`,
`weact-riscv`) or through `./shell.sh`. Edit `os_config.json` /
`os_config-weact-rp2350.json` for resource changes rather than editing
generated files under `build/`. Re-run configure after changing a JSON or
CMake module; build outputs and generated headers are disposable under
`build/`. When changing a key, edit the JSON and the matching validation in `os-config.cmake`, regenerate `build/*/gen/os_config.h`, and rebuild all affected presets before running the host and board gates.

Edit the source of truth (JSON, script or Markdown), regenerate through the normal build/PDF/script command, and verify the generated output and affected tests rather than patching generated files. Commit source changes together with regenerated artifacts that are tracked.
