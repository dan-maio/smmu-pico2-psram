---
title: "C++ exceptions and RTTI app"
subtitle: "Throw/catch, unwinding destructors and dynamic type checks on both roots (ARM and RISC-V, native and as a guest)"
date: "21 December 2026"
---


# C++ exceptions and RTTI app

## What this folder contains

`cppeh.cpp` tests `throw`/`catch` by value/reference/class, destructors during
unwinding and `typeid`/RTTI: `cppeh-arm.elf` with the ARM exception tables
(`.ARM.exidx`), `cppeh-riscv.elf` with DWARF frame tables (`.eh_frame`, registered by
`crtbegin-rv.o`). `Makefile` builds both with the required
exception flags. The fixture throws/catches several exception forms and exercises unwinding destructors and RTTI, requiring both unwind-table registration and a complete runtime personality/typeinfo path.

The current implementation files in this folder are `Makefile`, `cppeh.cpp`. The sources are fixture applications built as relocatable ELF apps (or standalone pushed apps) and exercised either on board through the shell/self-test or on Linux through the host shim. Each fixture defines `main()` or `app_entry` and reports failures through deterministic output and/or exit codes.

## Why it exists

Exception support is split between the app's unwind tables and the runtime
provided by the root OS or guest supervisor. This fixture verifies both the
standalone root runtime and the guest C++ runtime. Exception support is one of the hardest cross-ISA/guest contract areas, so this focused test catches table-format, export and unwinder regressions before they affect larger C++ apps.

Isolated app fixtures let loader, runtime, MMU/swap and SMP features be tested without making the kernel test code huge. Deterministic workloads and generated large fixtures cover both ordinary and edge-case sizes while keeping the test markers stable for automation and documentation.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/cppeh` and run `exec
cppeh-arm.elf` or `exec cppeh-riscv.elf` (native on its own root, a guest on the
other; `exec -u` runs a guest in user mode; or via the boot self-test). If unwind
registration changes, keep `app_elf_eh.ld`, `docs/cpp_apps_design.md` and the
guest runtime exports consistent. Build with the exception flags in the Makefile/CMake, run on both roots and as guest where supported, and keep unwind registration and runtime exports aligned with `docs/cpp_apps_design.md`.

Build with the folder Makefile or the image CMake flow, then run via `exec`/`spawn` on the relevant root (and as a guest where applicable), or through `./shell.sh --root arm|riscv --test` with the fixture seeded. After code/runtime changes, rerun the host gate and both board roots; update expected markers/counts only when behavior changes intentionally.
