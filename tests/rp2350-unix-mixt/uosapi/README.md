---
title: "µOS++ API test app (`uosapi`)"
subtitle: "Tests µOS++ clocks, mutexes, semaphores, event flags, queues and threads from an app"
date: "27 December 2026"
---


# µOS++ API test app (`uosapi`)

## What this folder contains

`uosapi.cpp` is a native app (`uosapi-arm.elf`, `uosapi-riscv.elf`, each for
its own root) that links directly against the kernel's µOS++ export table (`gen-uos-exports.py`). It checks `sysclock`, mutexes
(including timed/recursive cases), counting semaphores, event flags, message
queues, C API symbols and threads with app-owned stacks/process identity.
`Makefile` builds both ELFs. The C++ fixture links directly against the kernel's µOS++ export table and exercises clocks, mutexes, semaphores, event flags, message queues, C API symbols and threads with app-owned storage.

The current implementation files in this folder are `Makefile`, `uosapi.cpp`. The sources are fixture applications built as relocatable ELF apps (or standalone pushed apps) and exercised either on board through the shell/self-test or on Linux through the host shim. Each fixture defines `main()` or `app_entry` and reports failures through deterministic output and/or exit codes.

## Why it exists

The OS exports a controlled µOS++ API surface to native apps. This fixture
verifies the export table, ABI and runtime behavior (including locks and
thread cleanup) independently from the kernel's internal tests. Native apps are expected to use a controlled subset of µOS++ safely; this test verifies the export table and runtime behavior, including cleanup and process identity, without touching kernel internals.

Isolated app fixtures let loader, runtime, MMU/swap and SMP features be tested without making the kernel test code huge. Deterministic workloads and generated large fixtures cover both ordinary and edge-case sizes while keeping the test markers stable for automation and documentation.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/uosapi` and run `exec
uosapi-arm.elf` on the ARM root or `exec uosapi-riscv.elf` on the RISC-V root
(`exec -u` for user mode, without the timer part); the boot/shell tests run
both ways. On Linux
the host shim checks portable portions. Update the export generator and this
test together when adding exported symbols. Build with the Makefile/CMake and run on its root; update the export generator and this test together when adding/removing exported µOS++ symbols.

Build with the folder Makefile or the image CMake flow, then run via `exec`/`spawn` on the relevant root (and as a guest where applicable), or through `./shell.sh --root arm|riscv --test` with the fixture seeded. After code/runtime changes, rerun the host gate and both board roots; update expected markers/counts only when behavior changes intentionally.
