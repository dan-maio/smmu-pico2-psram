---
title: "Minimal C++ template app (`oper`)"
subtitle: "One C++ source built for both ARM and RISC-V with hardware/soft float"
date: "21 December 2026"
---


# Minimal C++ template app (`oper`)

## What this folder contains

`oper.cpp` defines tiny `add`/`prod` templates instantiated for `int` and
`float`; one source produces `oper-arm.elf` and `oper-riscv.elf`. The ARM
build uses the FPU (hard-float), while RISC-V computes floats in libgcc
software routines. `Makefile` builds both. The same C++ template source is compiled for hard-float ARM and soft-float RISC-V, producing two ELF fixtures from one algorithm.

The current implementation files in this folder are `Makefile`, `oper.cpp`. The sources are fixture applications built as relocatable ELF apps (or standalone pushed apps) and exercised either on board through the shell/self-test or on Linux through the host shim. Each fixture defines `main()` or `app_entry` and reports failures through deterministic output and/or exit codes.

## Why it exists

It is the smallest smoke test that the same C++ source can be compiled and
run on both ISAs, including C++ name mangling, relocations and float ABI
differences. It is a minimal end-to-end check of C++ compilation, float ABI differences, relocation and app output on both ISAs and in guest mode.

Isolated app fixtures let loader, runtime, MMU/swap, SMP and code-VMEM features be tested without making the kernel test code huge. Deterministic workloads and generated large fixtures cover both ordinary and edge-case sizes while keeping the test markers stable for automation and documentation.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/oper`. On board execute
`oper-arm.elf` and `oper-riscv.elf` (guest or native); the shell/self-test
also runs them. Host builds use the same source via the portability gate. Build with the Makefile or CMake, run both ELFs on the appropriate roots/guests, and use it as a first diagnostic when basic C++ app execution breaks.

Build with the folder Makefile or the image CMake flow, then run via `exec`/`spawn` on the relevant root (and as a guest where applicable), or through `./shell.sh --root arm|riscv --test` with the fixture seeded. After code/runtime changes, rerun the host gate and both board roots; update expected markers/counts only when behavior changes intentionally.
