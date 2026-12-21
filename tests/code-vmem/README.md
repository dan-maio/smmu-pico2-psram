---
title: "Host test for the portable code-VMEM core"
subtitle: "Unit tests for spans, faults, eviction, ISA mixing, CRC and overlay remapping"
date: "21 December 2026"
---


# Host test for the portable code-VMEM core

## What this folder contains

`test_code_vmem.c` exercises `tlb_smmu/code_vmem.c` without an RP2350, using
a small fake executable arena and scripted page callbacks. Its `Makefile`
builds and runs the test with the host compiler. The test file builds tiny fake page callbacks and exercises allocator geometry, fault/state transitions, pinned/resident/evicted pages, LRU behavior, mixed ISA spaces, CRC failures and overlay remap error paths without any hardware.

The current implementation files in this folder are `Makefile`, `test_code_vmem.c`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

The page-state machine, contiguous span allocator, LRU eviction, pinned/fixed
pages, mixed ARM/RISC-V ISA handling, CRC verification and Level-2A overlay
remapping are pure logic once the port callbacks are abstracted. Testing them
on Linux gives fast, deterministic coverage of error paths that are awkward
to trigger on hardware. `code_vmem.c` is deliberately hardware-independent; host-testing it makes rare failure paths deterministic and fast enough to run on every edit, while board tests cover the real cache-maintenance and Flash-backed integration around the same API.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

Run `make -C tests/code-vmem test` from the project root. The current suite
reports 191 checks with 0 failures. When changing `code_vmem.c` or its header,
extend this test for new states/error paths and rebuild both target presets
to ensure the board integration still compiles. Extend this test whenever a new state, error code or overlay rule is added, run `make -C tests/code-vmem test`, and verify the board presets still compile against the same public header.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
