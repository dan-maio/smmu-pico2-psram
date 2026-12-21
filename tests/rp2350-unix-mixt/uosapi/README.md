---
title: "µOS++ API test app (`uosapi`)"
subtitle: "Tests µOS++ clocks, mutexes, semaphores, event flags, queues and threads from an app"
date: "21 December 2026"
---

# µOS++ API test app (`uosapi`)

## What it contains

`uosapi.cpp` is a native ARM app that links directly against the kernel's
µOS++ export table (`gen-uos-exports.py`). It checks `sysclock`, mutexes
(including timed/recursive cases), counting semaphores, event flags, message
queues, C API symbols and threads with app-owned stacks/process identity.
`Makefile` builds the ELF.

## Why it exists

The OS exports a controlled µOS++ API surface to native apps. This fixture
verifies the export table, ABI and runtime behavior (including locks and
thread cleanup) independently from the kernel's internal tests.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/uosapi` and run `exec
uosapi-arm.elf` on the ARM root; the boot/shell tests also run it. On Linux
the host shim checks portable portions. Update the export generator and this
test together when adding exported symbols.
