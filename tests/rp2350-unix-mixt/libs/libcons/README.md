---
title: "Library chain consumer fixture (`libcons`)"
subtitle: "Library that imports `prov_value` from `libprov`"
date: "21 December 2026"
---

# Library chain consumer fixture (`libcons`)

## What this folder contains

`libcons.c`/`libcons.h` implement `cons_call()` on top of `prov_value()` from the provider library, testing a simple two-library dependency chain linked by `pc` test apps.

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
