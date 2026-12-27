---
title: "ARM guest supervisor for Core 1"
subtitle: "Supervisor scheduler, ARM guest runtime, exports and linker layout"
date: "21 December 2026"
---


# ARM guest supervisor for Core 1

## What this folder contains

When the Hazard3 RISC-V core is the root CPU, `arm_sup.c` runs on Core 1
and executes ARM Cortex-M33 guest apps. It includes: The ARM supervisor is the inverse of `rv_sup`: on a RISC-V root it runs Core 1 for ARM guest apps, handles mailbox RPCs and provides the ARM C++ runtime/exports needed by guest linking.

- `arm_entry.S` — vector table/startup.
- `arm_sup.c` — cooperative guest scheduler, loader/proxy loop and mailbox
  handling.
- `arm_rt.c` — guest C++ runtime: heap, new/delete, atexit (8 per task), guards and
  exceptions/unwinding helpers.
- `arm_exports.c` — export table matching `arm_sup_exports.h`.
- `arm_sup.ld` — 20 KB SRAM supervisor layout in the top reserve.

The current implementation files in this folder are `arm_entry.S`, `arm_exports.c`, `arm_rt.c`, `arm_sup.c`, `arm_sup.ld`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

It is the RISC-V-root mirror of `rv_sup`: it makes the opposite-ISA apps run
on Core 1 while Core 0 retains the kernel, TLB and flash/FAT services. The
shared mailbox layout lives in `../shared/guest_bridge.h`. It lets either ISA be the root without duplicating the kernel, while keeping guest runtime symbols in a separate ABI list that the root loader uses when relocating guest apps.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

CMake compiles `arm_sup.bin` and embeds it into RISC-V-root images. Run CPU1
switches through `exec` of an ARM app or the boot self-test. Add new guest
runtime exports in `../shared/arm_sup_exports.h` so the kernel and
`arm_exports.c` stay in the same order. CMake embeds the supervisor into RISC-V-root images; update `shared/arm_sup_exports.h` and the kernel proxy whenever the ARM guest runtime or RPC surface changes.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
