---
title: "Cross-library C++ exception fixture (`ehx`)"
subtitle: "Throws in one loaded library and catches in another through the cross-call trampoline"
date: "21 December 2026"
---

# Cross-library C++ exception fixture (`ehx`)

## What this folder contains

`ehx-catch.cpp` calls an imported function in `libcppeh` that throws a custom exception; the unwinder must cross the loader's `dl_cross_call` trampoline and match typeinfo by name. Built with exceptions/RTTI enabled for the exception library tests.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim.
