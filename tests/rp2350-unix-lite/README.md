---
title: "OS kernel and runtime sources"
subtitle: "Kernel main loop, FAT32 driver, linker layouts and the app ABI"
date: "21 December 2026"
---

# OS kernel and runtime sources

## What this folder contains

- `main.cpp` — the C++ kernel/shell: boot and self-test, process slots and
  admission, app loading (`exec`/cache/streamed relocation), code-VMEM hooks
  and overlay loading, MLFQ-free TLB integration, supervisor launch and guest
  RPC proxy, shell commands and test entry points.
- `fat32.cpp` / `fat32.h` — FAT32 filesystem support and the streamed file
  source used by the loader.
- `unix.ld` — SRAM/Flash linker layout, including the top SRAM reserve for
  the guest supervisor and mailbox.
- `unix_abi.h` — the app/kernel ABI: `.unix_needs` version-2 record, flags
  (`UNIX_CODE_IN_SRAM`, `UNIX_CODE_PAGED`, `UNIX_CODE_OVERLAY`), the
  `unix_api_t` syscall table and trap/fault constants.
- Subfolders: `apps/`, `apps_rv/`, `libunix/`, `rv_sup/`.

## Why it exists

A single source tree builds an ARM-root image, a RISC-V-root image and guest
execution on the opposite ISA. `main.cpp` owns the shared kernel policy while
`unix_abi.h` keeps apps, libraries, supervisors and kernel agree on ABI
layout. The linker script and ABI are deliberately kept beside the kernel so
generated offsets and the top-reserve layout stay reviewable.

## How to use it

Build through CMake presets (`arm`, `riscv`, or the WeAct presets) or
`./shell.sh`, which rebuilds automatically when sources change. On boot the
self-test runs before the shell; interact over UART or run `./shell.sh
--test`. Change the ABI only together with `libunix/unix.h`, the supervisor
runtimes and the documentation in `docs/new_app.md`.
