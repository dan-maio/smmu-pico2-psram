---
title: "C++ exception library headers"
subtitle: "Public headers for the cross-library exception fixture"
date: "21 December 2026"
---


# C++ exception library headers

## What this folder contains

`cppeh.h` and `cross-error.hpp` declare the exception-aware API and custom `cross_error` type shared by `libcppeh` and `ehx-catch.cpp`. Typeinfo matching relies on the same class name in both translation units. These headers define the cross-library exception type and helper declarations shared by the exception library implementation and its consumers.

The current implementation files in this folder are `cppeh.h`, `cross-error.hpp`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. Typeinfo matching by class name and a stable header layout are essential for exceptions thrown in one library and caught in another; keeping declarations common prevents mismatch.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Edit this header together with `src/cppeh.cpp` and `ehx`, rebuild both target and host variants, and rerun the C++ exception tests.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
