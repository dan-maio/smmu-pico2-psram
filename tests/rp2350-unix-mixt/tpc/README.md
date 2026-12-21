---
title: "Two-thread producer/consumer app (`tpc`)"
subtitle: "Same-process threads communicating through an atomic mailbox in VRAM"
date: "21 December 2026"
---

# Two-thread producer/consumer app (`tpc`)

## What it contains

`tpc.c` builds one source into `tpc-arm.elf`/`tpc-riscv.elf`. A worker
thread produces 20-character PING messages into a VRAM mailbox while the main
thread verifies sequence/length and consumes them. The full flag uses
cross-core coherent `sys_atomic_add`. `Makefile` builds it.

## Why it exists

It validates native thread creation/join, SMP scheduling on either core and
atomic operations in private virtual memory. Guest apps have no threads and
run the main-thread path only.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/tpc` and run on the matching
native root (`tpc-arm.elf` on ARM, `tpc-riscv.elf` on RISC-V); the boot and
shell tests also cover it. Host builds compile the portable version under
`host/` where applicable.
