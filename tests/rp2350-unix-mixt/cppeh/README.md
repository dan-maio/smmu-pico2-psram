---
title: "C++ exceptions and RTTI app"
subtitle: "Throw/catch, unwinding destructors and dynamic type checks on both ISAs"
date: "21 December 2026"
---

# C++ exceptions and RTTI app

## What it contains

`cppeh.cpp` tests `throw`/`catch` by value/reference/class, destructors during
unwinding, `typeid`/RTTI and exception tables (`.ARM.exidx` on ARM or DWARF
frame tables on RISC-V). `Makefile` builds the app with the required
exception flags.

## Why it exists

Exception support is split between the app's unwind tables and the runtime
provided by the root OS or guest supervisor. This fixture verifies both the
standalone root runtime and the guest C++ runtime.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/cppeh` and run `exec
cppeh-arm.elf` / `cppeh-riscv.elf` (or via the boot/shell tests). If unwind
registration changes, keep `app_elf_eh.ld`, `docs/cpp_apps_design.md` and the
guest runtime exports consistent.
