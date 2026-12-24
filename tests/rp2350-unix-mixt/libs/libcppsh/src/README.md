---
title: "C++ shared-library implementation"
subtitle: "C++/C-ABI widget implementation with constructors, methods and virtual calls"
date: "21 December 2026"
---


# C++ shared-library implementation

## What this folder contains

`cppsh-api.cpp` and `widget.cpp` implement the C++ shared library fixture `cppsh` (`sh-cppsh` test app) including allocation, method dispatch and global/static state behavior. The implementation provides C++ constructors, methods, virtual calls and allocation state behind the public widget API, testing shared C++ code and per-process globals.

The current implementation files in this folder are `cppsh-api.cpp`, `widget.cpp`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. C++ object layout, static initialization and virtual dispatch across a dynamically loaded module are key loader/runtime stress points; this fixture isolates them.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build via the parent Makefile/host gate, run `sh-cppsh`, and keep RTTI/exception usage consistent with the library's configured flags.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
