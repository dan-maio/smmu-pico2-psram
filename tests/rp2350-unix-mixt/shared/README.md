---
title: "Shared guest-bridge and supervisor headers"
subtitle: "Mailbox layout, supervisor placement constants and exported-symbol lists"
date: "21 December 2026"
---

# Shared guest-bridge and supervisor headers

## What this folder contains

- `guest_bridge.h` — the single-source mailbox definition shared by the root
  kernel and both guest supervisors: supervisor base/entry/stack addresses,
  RPC operation codes (`puts`, `mmap`, `code fault`, `overlay load`,
  `heap grow`, etc.), task state and layout checks.
- `arm_sup_exports.h` / `rv_sup_exports.h` — ordered symbol-export lists used
  by `arm_exports.c`/`rv_exports.c` and the root loader when linking guest
  app imports against the supervisor runtime.

## Why it exists

The two cores, two compilers and two instruction sets must agree on every
mailbox offset and exported symbol index. Defining them in one shared header
with compile-time checks prevents silent ABI drift between the kernel and
the supervisor binaries embedded in the image.

## How to use it

Include these headers from kernel/supervisor code only; never duplicate the
definitions. When adding a guest syscall/export, update the mailbox field or
export list, both supervisors (as applicable), `main.cpp` proxy and tests
together, and verify struct sizes with the existing static assertions.
