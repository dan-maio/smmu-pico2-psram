---
title: "Large streamed-relocation fixture (`huge`)"
subtitle: "Generated 8000-function app that exceeds the PSRAM app area and must stream-link to flash"
date: "21 December 2026"
---

# Large streamed-relocation fixture (`huge`)

## What it contains

`gen.py` generates `huge_gen.c` (8000 functions and a 128 KB constant table);
`huge.c` checks every function/table entry. Its loaded code exceeds 300 KB
and its ELF is over 500 KB, larger than the legacy PSRAM app area. `Makefile`
builds the fixture for ARM/RISC-V and the host gate.

## Why it exists

It proves the SCL streamed loader can link a large app directly into a flash
extent/XIP without first copying the whole app into RAM, and exercises the
loader's scratch/exidx handling for large inputs.

## How to use it

`huge-arm.elf` / `huge-riscv.elf` are optional and not part of the default
58-file `--all` seed; build with `make -C tests/rp2350-unix-mixt/huge` and
pass with `--app` or push to the card. The host portability gate includes the
stream-relocation comparison test. Run on board with `exec huge-arm.elf` /
`huge-riscv.elf`.
