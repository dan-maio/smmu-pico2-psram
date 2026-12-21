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
by `xpm install` / `package.json`). The toolchain files configure the bare-metal Arm and RISC-V compilers, target flags, include/sysroot behaviour and linker driver used for kernels, apps, libraries and supervisors.

The current implementation files in this folder are `arm-none-eabi-gcc.cmake`, `riscv-none-elf-gcc.cmake`. These are host-side build, documentation and provisioning helpers rather than code linked into the RP2350 firmware. They run during configure/build, documentation generation or card preparation, so a change here can affect every image or rendered page even though it never appears in a symbol table.

## Why it exists

Both Cortex-M33 and Hazard3 cores are built from the same CMake project, and
the image embeds apps and a supervisor for the opposite ISA. Keeping the
toolchain setup in dedicated files makes the root/guest cross-builds
predictable and keeps compiler flags out of the top-level build logic. Both ISAs must be built from the same tree and linked into one image, so a stable, explicit toolchain description is essential; putting these settings here also keeps compiler-specific flags out of app sources and reusable Makefiles.

Keeping generation and validation in scripts avoids duplicating constants and flag lists across profiles and keeps printable documentation reproducible. Failures should surface early at configure/build time or regenerated figures, not as a silently mismatched header or stale PDF.

## How to use it

Presets and `shell.sh` pass `CMAKE_TOOLCHAIN_FILE` automatically. Keep
`xpacks/.bin` first on `PATH` when invoking CMake directly. If a new
compiler/ABI option is needed, change the relevant toolchain file or the
profile CMake modules, then rebuild and re-run the host and board gates.
These files are generated from the µOS++ template lineage; prefer project
CMake options over local edits when possible. If a compiler update or new ABI flag is needed, change the toolchain file, remove stale CMake caches if required, then rebuild the kernels, embedded apps and host-compatible fixtures.

Edit the source of truth (JSON, script or Markdown), regenerate through the normal build/PDF/script command, and verify the generated output and affected tests rather than patching generated files. Commit source changes together with regenerated artifacts that are tracked.
