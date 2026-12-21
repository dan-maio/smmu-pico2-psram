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
- `Makefile` — standalone build of the runtime objects for fixtures.

## Why it exists

Apps are relocatable ELF files with no kernel and no libc. `libunix` gives
them a familiar C environment while keeping the ABI small enough for both
ISAs and guests. The `.unix_needs` metadata also lets an app request stack,
heap, thread-stack, paged/overlay and in-SRAM behavior at link time.

## How to use it

Normal apps simply `#include "unix.h"` and define `main`; link the matching
`libunix` objects (or build through CMake). CMake compiles matching host
equivalents for the Linux portability gate. Update `unix.h` and
`unix_abi.h` together when adding a syscall or needs field, and document the
change in `docs/new_app.md`.
