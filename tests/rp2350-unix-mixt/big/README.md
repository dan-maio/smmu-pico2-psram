---
title: "Large generated app fixture (`big`)"
subtitle: "Generated 1000-function app that stresses large code/data relocation"
date: "21 December 2026"
---

# Large generated app fixture (`big`)

## What it contains

`gen.py` generates `big_gen.c` (1000 functions and a 16 KB constant table),
`big.c` calls every function and checks the table values, and the `Makefile`
builds the fixture for host and target targets where applicable. The app is
well over 24 KB of code and 40 KB on disk, testing loaders/caches that cannot
assume a tiny image.

## Why it exists

Real applications exceed the small smoke-test sizes. This deterministic
fixture stresses relocation tables, large `.text` placement and cache/flash
extent handling without hand-writing thousands of lines.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/big` (or let CMake build the
built-in copy). Run on the board with `exec big-arm.elf` / `big-riscv.elf`
(or `spawn`), or through `test-shell.py` and the boot self-test. Regenerate
`big_gen.c` with `python3 gen.py` only when intentionally changing the test
shape; keep generated source in sync.
