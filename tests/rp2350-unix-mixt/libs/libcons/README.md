---
title: "Library chain consumer fixture (`libcons`)"
subtitle: "Library that imports `prov_value` from `libprov`"
date: "21 December 2026"
---


# Library chain consumer fixture (`libcons`)

## What this folder contains

`libcons.c`/`libcons.h` implement `cons_call()` on top of `prov_value()` from the provider library, testing a simple two-library dependency chain linked by `pc` test apps. The consumer library imports `prov_value` from `libprov` and exposes `cons_call`, creating a minimal two-library dependency chain without main imports.

The current implementation files in this folder are `libcons.c`, `libcons.h`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. It verifies deterministic per-app linking of chained libraries and symbol resolution across library boundaries.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build through the parent libs Makefile/host gate and run the `pc` test app; keep the library self-contained apart from the intended provider import.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
