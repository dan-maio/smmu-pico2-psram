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
layouts for ordinary and exception-enabled apps.

## Why it exists

These are the standard boot/runtime smoke tests for the ARM and RISC-V
roots, exercising paging, swapping, SMP scheduling, shared memory, terminal
demultiplexing and headless behavior. Their ELF files are embedded in the
kernel image and installed to FAT32 at boot (`--all`).

## How to use it

They build automatically as part of the image (see `cmake/guest-apps.cmake`).
On the board use `exec hello-arm.elf`, `spawn prod-arm.elf cons-arm.elf`,
`stress`-style loops, or simply run `./shell.sh --root arm --test`. Each
source also has a Linux-host path via the host shim where applicable; see
`tests/rp2350-unix-mixt/host/`.
