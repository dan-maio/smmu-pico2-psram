---
title: "C library fixture `c1`"
subtitle: "Loadable C library with static constructor, data/bss and cross-library relocation coverage"
date: "21 December 2026"
---


# C library fixture `c1`

## What this folder contains

`c1.c`/`c1.h` define a small C 'class' with constructor, `.data`, `.bss` and imports from the firmware-interface and `c2` libraries. It exercises relative, jump-slot and global-data relocations plus cross-library calls. Built as `c1-arm.lib`/`c1-riscv.lib` by the parent `libs/Makefile`; used by the library test apps and host `.so` gate. The `c1` fixture combines a static constructor, initialized/zero globals and imports from the firmware interface and `c2`, covering relative, jump-slot and data relocations across loadable libraries.

The current implementation files in this folder are `c1.c`, `c1.h`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. Cross-library calls and data must run with each library's own GOT/base context; `c1`/`c2` are built as an interdependent pair so relocation and trampoline bugs are exposed together.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build it through the parent `libs/Makefile` (and host `.so` gate), then run the library test apps; keep its exported symbols/signatures stable unless updating the corresponding checks.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
