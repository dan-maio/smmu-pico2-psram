---
title: "C++ shared-library headers"
subtitle: "Public C and C++ interfaces for the widget fixture library"
date: "21 December 2026"
---

# C++ shared-library headers

## What this folder contains

`cppsh.h` and `widget.hpp` declare the C-ABI entry points and C++ classes implemented by `libcppsh/src`. Shared by apps `sa`/`sb` to test C++ shared-library linking and per-process state.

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
