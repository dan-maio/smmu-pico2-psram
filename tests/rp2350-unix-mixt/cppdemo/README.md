---
title: "C++ object/global runtime demo app"
subtitle: "Global constructors/destructors, new/delete, static guards and virtual dispatch"
date: "21 December 2026"
---

# C++ object/global runtime demo app

## What it contains

`cppdemo.cpp` is a normal C++ `main()` app built as a relocatable ELF. It
exercises global objects with constructors/destructors, initialized and
zero-initialized globals, `new`/`delete`, virtual functions and C++ runtime
features provided by the OS/native runtime. `Makefile` builds the app.

## Why it exists

C++ apps require more than a flat binary loader: the runtime must run
constructors/destructors, resolve Itanium C++ ABI symbols and support
exceptions/guards where enabled. This fixture isolates those checks.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/cppdemo`; on hardware use
`exec cppdemo-arm.elf` (or the RISC-V variant on the corresponding root) and
check its PASS lines. It is also seeded by `--all` and covered by the boot
self-test and host portability gate.
