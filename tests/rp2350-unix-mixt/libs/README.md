---
title: "Shared-library and library-test fixtures"
subtitle: "Test apps plus C/C++ library fixtures for linking, unloading, shared data and newlib"
date: "21 December 2026"
---

# Shared-library and library-test fixtures

## What this folder contains

The top level holds library test applications built against the fixture
libraries: `sa.cpp` (C++ shared libs), `sb.cpp` (C++ + C libs), `sh.cpp`
(shared C library), `shx.c` (fixed-VA `.unix_share` shared data), `cb.c`
(library callback into app), `nl.c` (newlib app), `pc.c` (lib chain),
`myl.c` (constructor/interface chain), `cyc.c`, `eh.c`, plus `check.h` and
the `Makefile` that builds the `.lib` files and apps. Subdirectories contain
the individual library sources (`c1`, `c2`, `cbk`, `cpp3`, `ehx`, `fmiface`,
`libc`, `libcons`, `libcppeh`, `libcppsh`, `libprov`, `m`, `mylib1`,
`mylib2`, `shared`).

## Why it exists

`exec` resolves undefined symbols against `.lib` files on the card and
classifies them as per-app, per-slot, or fixed-VA shared libraries. These
fixtures exercise imports from the OS, app callbacks, cross-library calls,
constructors, exceptions, CoW shared data and full newlib.

## How to use it

Build fixtures with `make -C tests/rp2350-unix-mixt/libs` and run the test
apps through the board/host suites. In tests the names are informative only:
the loader discovers libraries by symbols. Keep `check.h` expected values in
sync when fixture behavior changes; see `docs/libraries.md` for the linking
rules.
