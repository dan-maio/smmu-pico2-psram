---
title: "Constructor-chain library `mylib1`"
subtitle: "Imports app globals/functions and math, with static initialization coverage"
date: "21 December 2026"
---


# Constructor-chain library `mylib1`

## What this folder contains

`mylib1.c`/`mylib1.h` import `AA`, `BB`, `s1`, `f`, `w` from main and libm, and provide exported globals/constructors for the `myl` chain test. It exercises a broad set of relocation types and init ordering. `mylib1` imports app globals/functions and libm while exporting initialized/zero globals and functions, covering a broad relocation/initialization surface.

The current implementation files in this folder are `mylib1.c`, `mylib1.h`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. It is part of the multi-library constructor chain that verifies dependency ordering and app-symbol resolution across several loaded libraries.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build with the parent libs Makefile/host gate and run the `myl` test app; preserve expected state transitions and exported symbols.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
