---
title: "C++ exception library implementation"
subtitle: "Builds the library that throws exceptions across module boundaries"
date: "21 December 2026"
---

# C++ exception library implementation

## What this folder contains

`cppeh.cpp` implements the exception-throwing helpers exported by `libcppeh-arm.lib`/`libcppeh-riscv.lib`. Built with exceptions/RTTI on; used by `ehx` and the exception test apps.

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
