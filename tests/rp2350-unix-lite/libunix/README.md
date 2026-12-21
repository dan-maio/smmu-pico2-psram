---
title: "Small C runtime and syscall library for apps"
subtitle: "crt0, syscall wrappers, stdio/string helpers, the app API header and UNIX_APP_NEEDS"
date: "21 December 2026"
---


# Small C runtime and syscall library for apps

## What this folder contains

- `crt0.c` — freestanding app entry glue that calls `main(argc, argv)` and
  exits through the OS.
- `sys.c` — thin wrappers that turn `unix.h` calls into the OS syscall table
  / `unix_api_t` operations.
- `stdio.c`, `string.c` — minimal printf/puts/string helpers used by small
  apps so they do not need the full newlib library.
- `unix.h` — the user-facing C API and the `UNIX_APP_NEEDS(...)` macro that
  emits the `.unix_needs` record (ABI v2).
- `Makefile` — standalone build of the runtime objects for fixtures. The runtime supplies startup, syscall wrappers, minimal formatting/string routines and the public `unix.h` API; the macro-generated `.unix_needs` record tells the OS the app's resource and paging requirements.

The current implementation files in this folder are `Makefile`, `crt0.c`, `stdio.c`, `string.c`, `sys.c`, `unix.h`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

Apps are relocatable ELF files with no kernel and no libc. `libunix` gives
them a familiar C environment while keeping the ABI small enough for both
ISAs and guests. The `.unix_needs` metadata also lets an app request stack,
heap, thread-stack, paged/overlay and in-SRAM behavior at link time. Apps are freestanding relocatable ELFs, so a small stable runtime is much cheaper and more predictable than pulling all of newlib into every app; host shims and target builds can share the same app source when the API stays thin.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

Normal apps simply `#include "unix.h"` and define `main`; link the matching
`libunix` objects (or build through CMake). CMake compiles matching host
equivalents for the Linux portability gate. Update `unix.h` and
`unix_abi.h` together when adding a syscall or needs field, and document the
change in `docs/new_app.md`. Link apps against the matching ISA runtime, guard Linux-only build differences with the host shim, and change ABI/API definitions in lockstep with `unix_abi.h`, the loader, supervisors and docs.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
