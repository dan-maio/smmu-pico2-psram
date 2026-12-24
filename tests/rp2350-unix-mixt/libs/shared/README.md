---
title: "Shared C/C++ library fixtures (`shp`, `shq`, `shc`)"
subtitle: "Per-slot and fixed-VA `.unix_share` libraries with private CoW data"
date: "21 December 2026"
---


# Shared C/C++ library fixtures (`shp`, `shq`, `shc`)

## What this folder contains

`shp.cpp`, `shq.cpp` and `shc.c` are the shared library sources used by the `sa`, `sb`, `cb` and `shx` tests. `shc` carries the `.unix_share` marker so its code is shared at a fixed VA and its writable data is copy-on-write per process; `shp`/`shq` test C++ shared code and cross-library dependencies. `shp`/`shq` are C++ shared-code fixtures while `shc` carries the `.unix_share` marker for fixed-VA shared code with per-process CoW writable data.

The current implementation files in this folder are `shc.c`, `shp.cpp`, `shq.cpp`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. These sources exercise both per-slot shared libraries and the fixed-VA global shared-library path, including virtual dispatch and private globals across concurrent apps.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build via the parent libs Makefile/host gate and run `sa`/`sb`/`cb`/`shx` tests; treat `.unix_share` marker or exported symbols as ABI when changing them.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
