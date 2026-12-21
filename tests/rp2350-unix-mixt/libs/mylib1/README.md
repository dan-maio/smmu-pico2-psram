---
title: "Constructor-chain library `mylib1`"
subtitle: "Imports app globals/functions and math, with static initialization coverage"
date: "21 December 2026"
---

# Constructor-chain library `mylib1`

## What this folder contains

`mylib1.c`/`mylib1.h` import `AA`, `BB`, `s1`, `f`, `w` from main and libm, and provide exported globals/constructors for the `myl` chain test. It exercises a broad set of relocation types and init ordering.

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
