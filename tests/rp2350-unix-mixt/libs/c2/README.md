---
title: "C library fixture `c2`"
subtitle: "Second C loadable library with static constructor, constants, data/bss and cross-library calls"
date: "21 December 2026"
---

# C library fixture `c2`

## What this folder contains

`c2.c`/`c2.h` import from `c1` and `cpp3` and from the firmware interface, testing cross-library jump slots and data exports. Built with the parent `libs/Makefile`; used by the library-link and relocation tests.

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
