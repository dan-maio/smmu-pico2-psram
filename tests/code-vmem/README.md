---
title: "Host test for the portable code-VMEM core"
subtitle: "Unit tests for spans, faults, eviction, ISA mixing, CRC and overlay remapping"
date: "21 December 2026"
---

# Host test for the portable code-VMEM core

## What this folder contains

`test_code_vmem.c` exercises `tlb_smmu/code_vmem.c` without an RP2350, using
a small fake executable arena and scripted page callbacks. Its `Makefile`
builds and runs the test with the host compiler.

## Why it exists

The page-state machine, contiguous span allocator, LRU eviction, pinned/fixed
pages, mixed ARM/RISC-V ISA handling, CRC verification and Level-2A overlay
remapping are pure logic once the port callbacks are abstracted. Testing them
on Linux gives fast, deterministic coverage of error paths that are awkward
to trigger on hardware.

## How to use it

Run `make -C tests/code-vmem test` from the project root. The current suite
reports 191 checks with 0 failures. When changing `code_vmem.c` or its header,
extend this test for new states/error paths and rebuild both target presets
to ensure the board integration still compiles.
