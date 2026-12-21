---
title: "Firmware-interface test library (`fmiface`)"
subtitle: "Defines the `main`-side symbols the SCL library fixtures import"
date: "21 December 2026"
---

# Firmware-interface test library (`fmiface`)

## What this folder contains

`fmiface.c` implements the symbols declared in `../include/fm-iface.h` (trace helpers, callback table, data values) for libraries such as `c1`/`c2`/`cpp3`. It replaces SCL's original main harness so the fixtures stay unchanged while output remains compact.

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
