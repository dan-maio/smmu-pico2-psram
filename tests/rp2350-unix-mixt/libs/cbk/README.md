---
title: "Library that calls back into the app (`cbk`)"
subtitle: "Tests app-exported symbols and coexistence with a fixed-VA shared library"
date: "21 December 2026"
---


# Library that calls back into the app (`cbk`)

## What this folder contains

`cbk.c` imports `app_cb`/`app_tag` from the app and `shc_sum` from the shared library `shc`. Because it needs app symbols it is linked with the app rather than shared; `cb` and `shx` test apps verify the behavior. This library imports symbols from the application (`app_cb`, `app_tag`) and from a shared library (`shc`), so it must be linked together with the app while `shc` remains shared.

The current implementation files in this folder are `cbk.c`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. It verifies classification of app-dependent libraries and confirms that app callbacks/global data can be resolved without forcing the shared library to become per-app.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Build through the parent libs Makefile and run the `cb`/`shx` scenarios on host and board; changes to library classification rules should be reflected in these checks.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
