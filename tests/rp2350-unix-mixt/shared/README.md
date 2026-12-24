---
title: "Shared guest-bridge and supervisor headers"
subtitle: "Mailbox layout, supervisor placement constants and exported-symbol lists"
date: "21 December 2026"
---


# Shared guest-bridge and supervisor headers

## What this folder contains

- `guest_bridge.h` — the mailbox definition used by `arm_sup` (the kernel
  and `rv_sup` include the matching `../../rp2350-unix-lite/rv_sup/rv_bridge.h`;
  both have static asserts): supervisor base/entry/stack addresses,
  RPC operation codes (`puts`, `mmap`,
  `heap grow`, etc.), task state and layout checks.
- `arm_sup_exports.h` / `rv_sup_exports.h` — ordered symbol-export lists used
  by `arm_exports.c`/`rv_exports.c` and the root loader when linking guest
  app imports against the supervisor runtime. The shared headers define the cross-core mailbox ABI, supervisor memory locations/RPC opcodes and ordered guest-runtime export lists used by both compilers and both cores.

The current implementation files in this folder are `arm_sup_exports.h`, `guest_bridge.h`, `rv_sup_exports.h`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

The two cores, two compilers and two instruction sets must agree on every
mailbox offset and exported symbol index. Defining them in one shared header
with compile-time checks prevents silent ABI drift between the kernel and
the supervisor binaries embedded in the image. These layouts are consumed by independently compiled ARM/RISC-V code, so a single header with static assertions is the only reliable way to prevent offset or symbol-index drift.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

Include these headers from kernel/supervisor code only; the mailbox is
defined in `guest_bridge.h` and `rv_bridge.h`: change both together. When adding a guest syscall/export, update the mailbox field or
export list, both supervisors (as applicable), `main.cpp` proxy and tests
together, and verify struct sizes with the existing static assertions. Include them from kernel/supervisor code, update all producers/consumers together when extending RPCs or exports, and keep the ABI checked by the boot tests and static asserts.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
