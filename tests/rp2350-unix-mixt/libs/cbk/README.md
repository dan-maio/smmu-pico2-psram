---
title: "Library that calls back into the app (`cbk`)"
subtitle: "Tests app-exported symbols and coexistence with a fixed-VA shared library"
date: "21 December 2026"
---

# Library that calls back into the app (`cbk`)

## What this folder contains

`cbk.c` imports `app_cb`/`app_tag` from the app and `shc_sum` from the shared library `shc`. Because it needs app symbols it is linked with the app rather than shared; `cb` and `shx` test apps verify the behavior.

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
