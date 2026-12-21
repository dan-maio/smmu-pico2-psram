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
park/unpark sequence. Supporting files:

- `rv_entry.S` — supervisor vector/startup entry.
- `rv_rt.c` — guest C++ runtime: slot heap/new/delete, atexit, static
  guards, exception/unwind support and heap-growth RPCs.
- `rv_exports.c` — symbol export table used by the ARM-root loader to link
  guest undefined symbols.
- `rv_bridge.h` — mailbox task/RPC constants shared with the kernel.
- `rv_sup.ld` — 8 KB SRAM layout and the flash XIP runtime slot.

## Why it exists

A root of one ISA can execute apps of the other ISA without rebooting.
Because the guest has no kernel and no independent MMU, `rv_sup` provides a
tiny monitor and runtime on Core 1 while Core 0 keeps ownership of Flash,
FAT32, the TLB and app slots.

## How to use it

The CMake guest-app rules build `rv_sup.bin` and `rv_sup_xip.bin` and embed
them into ARM-root images; no manual build is normally needed. The mailbox
layout is shared through `tests/rp2350-unix-mixt/shared/guest_bridge.h`.
When adding a guest syscall, update the kernel proxy in `main.cpp`,
`rv_sup.c`, the shared header and the guest-side `RV_RPC_*` code together.
