---
title: "C++ exception library headers"
subtitle: "Public headers for the cross-library exception fixture"
date: "21 December 2026"
---

# C++ exception library headers

## What this folder contains

`cppeh.h` and `cross-error.hpp` declare the exception-aware API and custom `cross_error` type shared by `libcppeh` and `ehx-catch.cpp`. Typeinfo matching relies on the same class name in both translation units.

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
