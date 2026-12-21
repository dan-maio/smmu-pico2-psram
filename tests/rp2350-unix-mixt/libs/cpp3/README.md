---
title: "C++ loadable library fixture `cpp3`"
subtitle: "C++ library with global constructor, hard-float math and C-ABI exports"
date: "21 December 2026"
---


# C++ loadable library fixture `cpp3`

## What this folder contains

`cpp3.cpp`/`cpp3.h` are built as a C++ loadable library with a global object constructor (`.init_array`) and imports of math/new from the runtime. It covers C++ library layout, constructors, cross-module calls and ABI-compatible C wrappers. The C++ library has a global constructor, math/new imports and a C-ABI surface, testing C++ library layout, `.init_array` execution and runtime linking.

The current implementation files in this folder are `cpp3.cpp`, `cpp3.h`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. Loadable C++ libraries need constructor/type/ABI handling distinct from plain C objects; this fixture ensures cross-module C++ calls and hard-float math work when linked dynamically.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build with the C++ library flags in the parent Makefile/host gate and run the library test apps; keep exception/RTTI settings consistent with the intended fixture mode.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
