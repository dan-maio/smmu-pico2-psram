---
title: "C library fixture `c1`"
subtitle: "Loadable C library with static constructor, data/bss and cross-library relocation coverage"
date: "21 December 2026"
---

# C library fixture `c1`

## What this folder contains

`c1.c`/`c1.h` define a small C 'class' with constructor, `.data`, `.bss` and imports from the firmware-interface and `c2` libraries. It exercises relative, jump-slot and global-data relocations plus cross-library calls. Built as `c1-arm.lib`/`c1-riscv.lib` by the parent `libs/Makefile`; used by the library test apps and host `.so` gate.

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
