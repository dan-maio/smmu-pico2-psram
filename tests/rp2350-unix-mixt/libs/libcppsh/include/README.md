---
title: "C++ shared-library headers"
subtitle: "Public C and C++ interfaces for the widget fixture library"
date: "21 December 2026"
---


# C++ shared-library headers

## What this folder contains

`cppsh.h` and `widget.hpp` declare the C-ABI entry points and C++ classes implemented by `libcppsh/src`. Used by the `sh-cppsh` test app (`sh.c`) to test C++ shared-library linking and per-process state. These headers expose the C ABI entry points and C++ widget/class declarations implemented by the shared C++ library fixture.

The current implementation files in this folder are `cppsh.h`, `widget.hpp`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. Consumers (`sa`/`sb`) must compile against the same class layout and C-ABI declarations so dynamic linking and virtual dispatch remain valid across module boundaries.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Keep declarations synchronized with `src/`, rebuild all consumers, and rerun the shared C++ library tests on host and board.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
