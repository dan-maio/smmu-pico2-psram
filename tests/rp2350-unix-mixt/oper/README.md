---
title: "Minimal C++ template app (`oper`)"
subtitle: "One C++ source built for both ARM and RISC-V with hardware/soft float"
date: "21 December 2026"
---

# Minimal C++ template app (`oper`)

## What it contains

`oper.cpp` defines tiny `add`/`prod` templates instantiated for `int` and
`float`; one source produces `oper-arm.elf` and `oper-riscv.elf`. The ARM
build uses the FPU (hard-float), while RISC-V computes floats in libgcc
software routines. `Makefile` builds both.

## Why it exists

It is the smallest smoke test that the same C++ source can be compiled and
run on both ISAs, including C++ name mangling, relocations and float ABI
differences.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/oper`. On board execute
`oper-arm.elf` and `oper-riscv.elf` (guest or native); the shell/self-test
also runs them. Host builds use the same source via the portability gate.
