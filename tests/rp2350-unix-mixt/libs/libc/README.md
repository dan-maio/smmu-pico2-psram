---
title: "Newlib syscall shim and library-call checker"
subtitle: "Minimal target syscall support for newlib plus a script checking short-call relocation safety"
date: "21 December 2026"
---


# Newlib syscall shim and library-call checker

## What this folder contains

`sys.c` supplies the small syscall layer newlib/libm need on the target; `calls.sh` inspects an ARM library's relocations to ensure only the syscall shim uses short calls out of the library. Host builds use the host libc directly. `sys.c` is the tiny target-side newlib syscall shim and `calls.sh` audits ARM library relocations to ensure only that shim may use out-of-library short calls.

The current implementation files in this folder are `calls.sh`, `sys.c`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. Newlib expects syscall hooks on the target while long-range calls from a library to kernel/supervisor code may exceed Thumb BL range; the shim and checker enforce that separation.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build/host-check via the parent gates and rerun `calls.sh` when library compilation flags change; never route arbitrary library calls directly to far kernel symbols.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
