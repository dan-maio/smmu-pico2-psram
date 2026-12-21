---
title: "Cross-library C++ exception fixture (`ehx`)"
subtitle: "Throws in one loaded library and catches in another through the cross-call trampoline"
date: "21 December 2026"
---


# Cross-library C++ exception fixture (`ehx`)

## What this folder contains

`ehx-catch.cpp` calls an imported function in `libcppeh` that throws a custom exception; the unwinder must cross the loader's `dl_cross_call` trampoline and match typeinfo by name. Built with exceptions/RTTI enabled for the exception library tests. The `ehx` catch helper calls a throwing routine in `libcppeh`, forcing the unwinder to traverse the loader's cross-library trampoline frame before landing in the local catch block.

The current implementation files in this folder are `ehx-catch.cpp`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. Cross-library exception propagation is sensitive to unwind descriptors and typeinfo matching; this focused test catches trampoline/frame-layout regressions that ordinary function-call tests miss.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build with exceptions/RTTI enabled in the parent Makefile or host gate and run the exception test app; preserve unwind annotations when touching the loader trampoline.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
