---
title: "Firmware-interface test library (`fmiface`)"
subtitle: "Defines the `main`-side symbols the SCL library fixtures import"
date: "21 December 2026"
---


# Firmware-interface test library (`fmiface`)

## What this folder contains

`fmiface.c` implements the symbols declared in `../include/fm-iface.h` (trace helpers, callback table, data values) for libraries such as `c1`/`c2`/`cpp3`. It replaces SCL's original main harness so the fixtures stay unchanged while output remains compact. `fmiface` supplies the `main`-side symbols and trace/data callbacks that the SCL-derived library fixtures import, keeping those fixtures unchanged while adapting them to this OS.

The current implementation files in this folder are `fmiface.c`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. It isolates harness-specific definitions in one library so the tested library code remains identical to upstream and the expected checks stay traceable.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Rebuild through the parent libs Makefile/host gate and run the fixture apps; if fixture imports change, update the matching declarations and `check.h` expectations together.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
