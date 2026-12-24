---
title: "RISC-V guest supervisor for Core 1"
subtitle: "Supervisor scheduler, guest C++ runtime, mailbox bridge and linker layout"
date: "21 December 2026"
---


# RISC-V guest supervisor for Core 1

## What this folder contains

`rv_sup.c` runs on Core 1 when the ARM Cortex-M33 is the root CPU. It
launches and schedules RISC-V guest apps, services their syscalls/VRAM traps
through the shared mailbox and performs the guest side of the ISA-switch
park/unpark sequence. Supporting files: The supervisor owns Core 1 while the ARM root is active on Core 0: it schedules RISC-V guests, forwards syscalls/traps through the mailbox and supplies a guest C++ runtime without independent filesystem or TLB access.

- `rv_entry.S` — supervisor vector/startup entry.
- `rv_rt.c` — guest C++ runtime: slot heap/new/delete, atexit, static
  guards, exception/unwind support and heap-growth RPCs.
- `rv_exports.c` — symbol export table used by the ARM-root loader to link
  guest undefined symbols.
- `rv_bridge.h` — mailbox task/RPC constants shared with the kernel.
- `rv_sup.ld` — 8 KB SRAM layout and the flash XIP runtime slot.

The current implementation files in this folder are `rv_bridge.h`, `rv_entry.S`, `rv_exports.c`, `rv_rt.c`, `rv_sup.c`, `rv_sup.ld`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

A root of one ISA can execute apps of the other ISA without rebooting.
Because the guest has no kernel and no independent MMU, `rv_sup` provides a
tiny monitor and runtime on Core 1 while Core 0 keeps ownership of Flash,
FAT32, the TLB and app slots. This split lets the ARM kernel own privileged resources while RISC-V apps still run at near-native speed, and the supervisor export table plus mailbox header keep guest linking/syscalls deterministic.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

The CMake guest-app rules build `rv_sup.bin` and `rv_sup_xip.bin` and embed
them into ARM-root images; no manual build is normally needed. The mailbox
layout is `rv_bridge.h` here (the kernel includes it too; `arm_sup` uses the
matching `tests/rp2350-unix-mixt/shared/guest_bridge.h`).
When adding a guest syscall, update the kernel proxy in `main.cpp`,
`rv_sup.c`, the shared header and the guest-side `RV_RPC_*` code together. CMake embeds the built binaries into ARM-root images; when adding a guest syscall or runtime symbol, update the supervisor proxy, kernel RPC handler, shared mailbox header and tests together.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
