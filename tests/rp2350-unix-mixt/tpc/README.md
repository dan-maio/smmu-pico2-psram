---
title: "Two-thread producer/consumer app (`tpc`)"
subtitle: "Same-process threads communicating through an atomic mailbox in VRAM"
date: "21 December 2026"
---


# Two-thread producer/consumer app (`tpc`)

## What this folder contains

`tpc.c` builds one source into `tpc-arm.elf`/`tpc-riscv.elf`. A worker
thread produces 20-character PING messages into a VRAM mailbox while the main
thread verifies sequence/length and consumes them. The full flag uses
cross-core coherent `sys_atomic_add`. `Makefile` builds it. The app uses two threads of one process with an atomic mailbox in private VRAM: the worker produces fixed-size PING messages and the main thread checks sequence/length and consumes them.

The current implementation files in this folder are `Makefile`, `tpc.c`. The sources are fixture applications built as relocatable ELF apps (or standalone pushed apps) and exercised either on board through the shell/self-test or on Linux through the host shim. Each fixture defines `main()` or `app_entry` and reports failures through deterministic output and/or exit codes.

## Why it exists

It validates native thread creation/join, SMP scheduling on either core and
atomic operations in private virtual memory. Guest apps have no threads and
run the main-thread path only. It validates thread creation/join, cross-core scheduling and coherent atomics inside a paged address space, while remaining a small deterministic fixture for the shell/self-test suites.

Isolated app fixtures let loader, runtime, MMU/swap and SMP features be tested without making the kernel test code huge. Deterministic workloads and generated large fixtures cover both ordinary and edge-case sizes while keeping the test markers stable for automation and documentation.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/tpc` and run on the matching
native root (`tpc-arm.elf` on ARM, `tpc-riscv.elf` on RISC-V); the host gate also
runs it (the boot self-test and `test-shell.py` do not). Host builds compile the portable version under
`host/` where applicable. Build with the folder Makefile, run on the native root matching the ELF ISA, and keep guest behaviour (main thread only) documented; host builds cover the portable portion.

Build with the folder Makefile or the image CMake flow, then run via `exec`/`spawn` on the relevant root (and as a guest where applicable), or through `./shell.sh --root arm|riscv --test` with the fixture seeded. After code/runtime changes, rerun the host gate and both board roots; update expected markers/counts only when behavior changes intentionally.
