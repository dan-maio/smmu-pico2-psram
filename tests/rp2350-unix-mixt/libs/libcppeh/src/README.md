---
title: "C++ exception library implementation"
subtitle: "Builds the library that throws exceptions across module boundaries"
date: "21 December 2026"
---


# C++ exception library implementation

## What this folder contains

`cppeh.cpp` implements the exception-throwing helpers exported by `libcppeh-arm.lib`/`libcppeh-riscv.lib`. Built with exceptions/RTTI on; used by `ehx` and the exception test apps. The implementation builds with exceptions/RTTI and exports helpers that throw custom exceptions; it is linked as a loadable library and consumed by `ehx` and app tests.

The current implementation files in this folder are `cppeh.cpp`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. Keeping the thrower in a separate loadable module exercises cross-library unwinding and runtime export resolution that single-module C++ tests cannot cover.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build via the parent libs Makefile or host gate and run the exception fixtures; verify unwind behavior on both ISAs and guest paths where exceptions are supported.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
