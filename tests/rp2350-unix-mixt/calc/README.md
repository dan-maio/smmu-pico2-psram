---
title: "Floating-point calculator app (`calc`)"
subtitle: "Standalone FPU/VRAM smoke test with SD log output"
date: "21 December 2026"
---


# Floating-point calculator app (`calc`)

## What this folder contains

`calc.c` is a standalone C app that maps an 8 MB private float array, sums
values across 16 pages on the hardware FPU, writes `/CALC.LOG` to the SD
card and returns a checksum-derived exit status. `Makefile` builds the ELF
outside the firmware image. The app combines an 8 MB private float mapping, arithmetic over many pages and an SD log write; the Makefile builds it as a standalone easily pushed ELF.

The current implementation files in this folder are `Makefile`, `calc.c`. The sources are fixture applications built as relocatable ELF apps (or standalone pushed apps) and exercised either on board through the shell/self-test or on Linux through the host shim. Each fixture defines `main()` or `app_entry` and reports failures through deterministic output and/or exit codes.

## Why it exists

It is an easy-to-push app used to verify FPU support, VRAM mapping, FAT32
file writes and dynamic app loading without rebuilding the OS image. It provides a quick user-level check of FPU/soft-float compilation, VRAM allocation, swap interaction and FAT32 writes without needing to reflash the kernel.

Isolated app fixtures let loader, runtime, MMU/swap, SMP and code-VMEM features be tested without making the kernel test code huge. Deterministic workloads and generated large fixtures cover both ordinary and edge-case sizes while keeping the test markers stable for automation and documentation.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/calc`, copy with
`./shell.sh --push build/.../calc-arm.elf` (or build target path per
Makefile), then run `exec calc-arm.elf` from the shell. The boot/shell tests
also exercise it when seeded. Check `/CALC.LOG` with `cat`. Build, push or seed the ELF, execute it from the shell, and inspect `/CALC.LOG` and exit status; this is also a common smoke app in the automated shell tests.

Build with the folder Makefile or the image CMake flow, then run via `exec`/`spawn` on the relevant root (and as a guest where applicable), or through `./shell.sh --root arm|riscv --test` with the fixture seeded. After code/runtime changes, rerun the host gate and both board roots; update expected markers/counts only when behavior changes intentionally.
