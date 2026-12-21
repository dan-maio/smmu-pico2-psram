---
title: "Shared library interface headers"
subtitle: "Common ABI declarations shared by the firmware-interface and library fixtures"
date: "21 December 2026"
---


# Shared library interface headers

## What this folder contains

`fm-iface.h` defines the `FmInfo` struct and trace/data symbols exported by the firmware test interface and consumed by loadable libraries. Kept separate so all fixture sources agree on struct layout and symbol signatures. `fm-iface.h` declares the shared firmware-interface structs and symbols so the harness library and loadable fixtures agree on ABI and struct layout.

The current implementation files in this folder are `fm-iface.h`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently. A common header avoids silent layout mismatches between separately compiled libraries; any change here affects both definitions and consumers and should be treated as an ABI change.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim. Update the interface library and all fixture consumers together, rebuild host and target fixtures, and rerun the library test suite.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
