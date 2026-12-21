---
title: "Second constructor-chain library `mylib2`"
subtitle: "Sibling library for the multi-library initialization chain test"
date: "21 December 2026"
---


# Second constructor-chain library `mylib2`

## What this folder contains

`mylib2.c`/`mylib2.h` import app symbols and provide initialized/zero globals and functions used alongside `mylib1` and `fmiface` in the `myl` test app to verify dependency ordering and data state. `mylib2` is the sibling library in the initialization/relocation chain, importing app symbols and exporting its own globals/functions alongside `mylib1`.

The current implementation files in this folder are `mylib2.c`, `mylib2.h`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. Having two similar but distinct modules checks that each library's data state and call context stay isolated while initialization order is deterministic.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build through the parent Makefile/host gate and run the `myl` chain test; update expectations together with `mylib1` if fixtures change.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
