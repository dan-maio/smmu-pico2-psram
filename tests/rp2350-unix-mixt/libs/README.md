---
title: "Shared-library and library-test fixtures"
subtitle: "Test apps plus C/C++ library fixtures for linking, unloading, shared data and newlib"
date: "21 December 2026"
---


# Shared-library and library-test fixtures

## What this folder contains

The top level holds library test applications built against the fixture
libraries: `sa.cpp` (C++ shared libs), `sb.cpp` (C++ + C libs), `sh.c`
(shared C library), `shx.c` (fixed-VA `.unix_share` shared data), `cb.c`
(library callback into app), `nl.c` (newlib app), `pc.c` (lib chain),
`myl.c` (constructor/interface chain), `cyc.c`, `eh.c`, `alt.c` (`exec -l`
library choice), plus `check.h` and
the `Makefile` that builds the `.lib` files and apps. Subdirectories contain
the individual library sources (`alt`, `c1`, `c2`, `cbk`, `cpp3`, `ehx`, `fmiface`,
`libc`, `libcons`, `libcppeh`, `libcppsh`, `libprov`, `m`, `mylib1`,
`mylib2`, `shared`). The folder builds both reusable `.lib` fixtures and executable test apps; app names encode scenarios such as shared C/C++ libraries, fixed-VA CoW data, cross-library cycles, newlib and constructors.

The current implementation files in this folder are `Makefile`, `alt.c`, `cb.c`, `check.h`, `cyc.c`, `eh.c`, `myl.c`, `nl.c`, `pc.c`, `sa.cpp`, `sb.cpp`, `sh.c`, `shx.c`. The fixture library is built as a relocatable `.lib` for each target ISA and as a hosted `.so` for Linux tests, then discovered and linked by the OS loader through its undefined/exported symbols rather than by a fixed list. Its globals/rodata and constructor/exception metadata follow the loader's library model.

## Why it exists

`exec` resolves undefined symbols against `.lib` files on the card and
classifies them as per-app, per-slot, or fixed-VA shared libraries. These
fixtures exercise imports from the OS, app callbacks, cross-library calls,
constructors, exceptions, CoW shared data and full newlib. Library discovery/linking is one of the most dynamic parts of the OS; these fixtures deliberately cover OS imports, app callbacks, cross-library trampolines, shared globals and fixed-VA placement so each rule is exercised.

Dynamic library support spans symbol resolution, per-slot versus shared/fixed-VA placement, relocations, constructors and cleanup. Small libraries with targeted dependencies make each rule independently testable and expose cross-library trampoline or state-isolation bugs early.

## How to use it

Build fixtures with `make -C tests/rp2350-unix-mixt/libs` and run the test
apps through the board/host suites. In tests the names are informative only:
the loader discovers libraries by symbols. Keep `check.h` expected values in
sync when fixture behavior changes; see `docs/libraries.md` for the linking
rules. Build fixtures with the folder Makefile or host gate, run the corresponding apps through board/host suites, and keep `check.h` expectations synchronized with source changes.

Build through `tests/rp2350-unix-mixt/libs/Makefile` or the host gate, then run the consuming test apps on host and board. Keep exported names and ABI unchanged unless updating all consumers and `check.h`; see `docs/libraries.md` for placement rules and expected behavior.
