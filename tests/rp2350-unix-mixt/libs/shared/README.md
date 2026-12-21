---
title: "Shared C/C++ library fixtures (`shp`, `shq`, `shc`)"
subtitle: "Per-slot and fixed-VA `.unix_share` libraries with private CoW data"
date: "21 December 2026"
---

# Shared C/C++ library fixtures (`shp`, `shq`, `shc`)

## What this folder contains

`shp.cpp`, `shq.cpp` and `shc.c` are the shared library sources used by `sa`, `sb`, `sh` and `shx` tests. `shc` carries the `.unix_share` marker so its code is shared at a fixed VA and its writable data is copy-on-write per process; `shp`/`shq` test C++ shared code and cross-library dependencies.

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
