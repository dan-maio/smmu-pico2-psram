---
title: "Math library fixture (`m`)"
subtitle: "Newlib libm wrapper library with its own errno storage for guest apps"
date: "21 December 2026"
---


# Math library fixture (`m`)

## What this folder contains

`m.c` links selected libm routines (`sinf`, `cosf`, `logf`, `sqrtf`, `log`) into a loadable library and provides a library-local `__errno` word. Native apps normally get math from the OS; guests and their libraries load this fixture. The math library wraps selected newlib libm routines and supplies its own `__errno` storage so guest apps and their libraries can link math independently.

The current implementation files in this folder are `m.c`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. Guests cannot always obtain libm from the root OS runtime; this fixture tests math-library resolution and per-library errno isolation.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build via the parent libs Makefile/host gate and run the guest/library tests; update symbol selection if new math entry points are needed.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
