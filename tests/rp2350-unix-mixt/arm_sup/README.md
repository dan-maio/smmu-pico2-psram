---
title: "ARM guest supervisor for Core 1"
subtitle: "Supervisor scheduler, ARM guest runtime, exports and linker layout"
date: "21 December 2026"
---

# ARM guest supervisor for Core 1

## What this folder contains

When the Hazard3 RISC-V core is the root CPU, `arm_sup.c` runs on Core 1
and executes ARM Cortex-M33 guest apps. It includes:

- `arm_entry.S` — vector table/startup.
- `arm_sup.c` — cooperative guest scheduler, loader/proxy loop and mailbox
  handling.
- `arm_rt.c` — guest C++ runtime: heap, new/delete, atexit, guards and
  exceptions/unwinding helpers.
- `arm_exports.c` — export table matching `arm_sup_exports.h`.
- `arm_sup.ld` — 20 KB SRAM supervisor layout in the top reserve.

## Why it exists

It is the RISC-V-root mirror of `rv_sup`: it makes the opposite-ISA apps run
on Core 1 while Core 0 retains the kernel, TLB and flash/FAT services. The
shared mailbox layout lives in `../shared/guest_bridge.h`.

## How to use it

CMake compiles `arm_sup.bin` and embeds it into RISC-V-root images. Run CPU1
switches through `exec` of an ARM app or the boot self-test. Add new guest
runtime exports in `../shared/arm_sup_exports.h` so the kernel and
`arm_exports.c` stay in the same order.
