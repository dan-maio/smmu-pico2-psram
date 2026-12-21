---
title: "Newlib syscall shim and library-call checker"
subtitle: "Minimal target syscall support for newlib plus a script checking short-call relocation safety"
date: "21 December 2026"
---

# Newlib syscall shim and library-call checker

## What this folder contains

`sys.c` supplies the small syscall layer newlib/libm need on the target; `calls.sh` inspects an ARM library's relocations to ensure only the syscall shim uses short calls out of the library. Host builds use the host libc directly.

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
