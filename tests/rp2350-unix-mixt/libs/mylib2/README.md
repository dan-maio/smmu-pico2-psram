---
title: "Second constructor-chain library `mylib2`"
subtitle: "Sibling library for the multi-library initialization chain test"
date: "21 December 2026"
---

# Second constructor-chain library `mylib2`

## What this folder contains

`mylib2.c`/`mylib2.h` import app symbols and provide initialized/zero globals and functions used alongside `mylib1` and `fmiface` in the `myl` test app to verify dependency ordering and data state.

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
