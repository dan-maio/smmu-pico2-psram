---
title: "Chain provider library (`libprov`)"
subtitle: "Self-contained provider implementation for the `libcons` chain"
date: "21 December 2026"
---

# Chain provider library (`libprov`)

## What this folder contains

`libprov.c`/`libprov.h` export `prov_value()` with no imports from main, serving as the base of the consumer/provider library chain tested by `pc` apps.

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
