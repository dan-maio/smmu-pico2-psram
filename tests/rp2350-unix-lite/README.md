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
- Subfolders: `apps/`, `apps_rv/`, `libunix/`, `rv_sup/`. The C++ kernel implements boot/self-test, shell commands, app loading and caching, TLB and code-VMEM integration, guest-supervisor proxying and process admission; the FAT/ABI/linker files complete the OS contract.

The current implementation files in this folder are `fat32.cpp`, `fat32.h`, `main.cpp`, `unix.ld`, `unix_abi.h`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

A single source tree builds an ARM-root image, a RISC-V-root image and guest
execution on the opposite ISA. `main.cpp` owns the shared kernel policy while
`unix_abi.h` keeps apps, libraries, supervisors and kernel agree on ABI
layout. The linker script and ABI are deliberately kept beside the kernel so
generated offsets and the top-reserve layout stay reviewable. Keeping policy in one shared kernel source avoids divergent ARM/RISC-V implementations and lets the same loader/ABI tests run on both roots, while the linker script and ABI header make memory layout and syscall contracts explicit.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

Build through CMake presets (`arm`, `riscv`, or the WeAct presets) or
`./shell.sh`, which rebuilds automatically when sources change. On boot the
self-test runs before the shell; interact over UART or run `./shell.sh
--test`. Change the ABI only together with `libunix/unix.h`, the supervisor
runtimes and the documentation in `docs/new_app.md`. Build through CMake presets, watch the boot self-test before interacting, and update `unix_abi.h`, `libunix`, supervisors and docs together when changing ABI fields or syscalls.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
