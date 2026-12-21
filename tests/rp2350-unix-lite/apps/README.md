---
title: "Built-in ARM PIC test apps"
subtitle: "Relocatable C test applications embedded in the firmware and seeded at boot"
date: "21 December 2026"
---


# Built-in ARM PIC test apps

## What this folder contains

The ARM C apps built as relocatable ELF objects by the CMake guest-apps
rules: `hello.c` (VRAM/log smoke test), `vmem.c` (16 MB virtual-memory and
swap stress), `smpapp.c` (two-thread SMP/OFFLOAD test), `prod.c` and
`cons.c` with `ipc_ring.h` (lock-free cross-ASID shared-memory pipeline),
`quiet.c` (headless app with no terminal), and `case.c` (interactive keyboard
case-swapping app). `app_elf.ld` and `app_elf_eh.ld` are the partial-link
layouts for ordinary and exception-enabled apps. These compact C apps exercise VMEM/SHM/SMP/terminal/headless paths; their linker scripts produce relocatable PIC ELFs and their names are embedded in the seed table by CMake and installed on FAT32 at boot.

The current implementation files in this folder are `app_elf.ld`, `app_elf_eh.ld`, `case.c`, `cons.c`, `hello.c`, `ipc_ring.h`, `prod.c`, `quiet.c`, `smpapp.c`, `vmem.c`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

These are the standard boot/runtime smoke tests for the ARM and RISC-V
roots, exercising paging, swapping, SMP scheduling, shared memory, terminal
demultiplexing and headless behavior. Their ELF files are embedded in the
kernel image and installed to FAT32 at boot (`--all`). They are the smallest reproducible probes for core OS behavior on both roots and as guests, with deterministic exit codes/output that the boot and shell suites can validate without complex setup.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

They build automatically as part of the image (see `cmake/guest-apps.cmake`).
On the board use `exec hello-arm.elf`, `spawn prod-arm.elf cons-arm.elf`,
`stress`-style loops, or simply run `./shell.sh --root arm --test`. Each
source also has a Linux-host path via the host shim where applicable; see
`tests/rp2350-unix-mixt/host/`. Run them via `exec`/`spawn` on hardware or through the CMake-built host equivalents; keep their exit conventions stable and avoid app-specific changes that alter the shared test expectations.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
