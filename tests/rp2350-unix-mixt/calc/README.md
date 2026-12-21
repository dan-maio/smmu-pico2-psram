---
title: "Floating-point calculator app (`calc`)"
subtitle: "Standalone FPU/VRAM smoke test with SD log output"
date: "21 December 2026"
---

# Floating-point calculator app (`calc`)

## What it contains

`calc.c` is a standalone C app that maps an 8 MB private float array, sums
values across 16 pages on the hardware FPU, writes `/CALC.LOG` to the SD
card and returns a checksum-derived exit status. `Makefile` builds the ELF
outside the firmware image.

## Why it exists

It is an easy-to-push app used to verify FPU support, VRAM mapping, FAT32
file writes and dynamic app loading without rebuilding the OS image.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/calc`, copy with
`./shell.sh --push build/.../calc-arm.elf` (or build target path per
Makefile), then run `exec calc-arm.elf` from the shell. The boot/shell tests
also exercise it when seeded. Check `/CALC.LOG` with `cat`.
