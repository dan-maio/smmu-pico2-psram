---
title: "RISC-V µOS++ harness configuration override"
subtitle: "Caps RTOS dynamic memory and disables oversized RAM-disk tests on RP2350"
date: "21 December 2026"
---

# RISC-V µOS++ harness configuration override

## What this folder contains

`os-app-config.h` is selected ahead of µOS++'s default harness configuration
when building the RISC-V root. It includes the default file and then adjusts
RTOS dynamic-memory limits and removes test cases whose RAM disks do not fit
the RP2350's SRAM.

## Why it exists

The upstream µOS++ harness assumes a much larger dynamic arena. On the
RP2350, allowing those defaults causes `bad_alloc` before the scheduler
starts; capping the arena matches the board's real free-store budget while
keeping the rest of the upstream tests intact.

## How to use it

It is picked up automatically through the include path for the RISC-V
presets. Modify only when the RISC-V kernel memory budget changes; keep the
values consistent with `unix_rv.ld` and the root documentation, then rebuild
and run the relevant host/board tests.
