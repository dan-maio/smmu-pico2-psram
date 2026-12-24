---
title: "Large generated app fixture (`big`)"
subtitle: "Generated 1000-function app that stresses large code/data relocation"
date: "21 December 2026"
---


# Large generated app fixture (`big`)

## What this folder contains

`gen.py` generates `big_gen.c` (1000 functions and a 16 KB constant table),
`big.c` calls every function and checks the table values, and the `Makefile`
builds `big-arm.elf` and `big-riscv.elf` (the host build is in `../host/Makefile`). The app is
well over 24 KB of code and 40 KB on disk, testing loaders/caches that cannot
assume a tiny image. The fixture is generated deterministically by `gen.py` and intentionally produces a large function table and code image; `big.c` walks every generated function and table entry to detect relocation/placement corruption.

The current implementation files in this folder are `Makefile`, `big.c`, `big_gen.c`, `gen.py`. The sources are fixture applications built as relocatable ELF apps (or standalone pushed apps) and exercised either on board through the shell/self-test or on Linux through the host shim. Each fixture defines `main()` or `app_entry` and reports failures through deterministic output and/or exit codes.

## Why it exists

Real applications exceed the small smoke-test sizes. This deterministic
fixture stresses relocation tables, large `.text` placement and cache/flash
extent handling without hand-writing thousands of lines. Large apps exercise linker/cache limits that tiny hello/vmem probes never reach; generation keeps the source reproducible and makes the size adjustable without hand-maintaining thousands of functions.

Isolated app fixtures let loader, runtime, MMU/swap and SMP features be tested without making the kernel test code huge. Deterministic workloads and generated large fixtures cover both ordinary and edge-case sizes while keeping the test markers stable for automation and documentation.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/big` (or let `shell.sh --all`
build and seed it). Run on the board with `exec big-arm.elf` / `big-riscv.elf`
(or `spawn`), or through the boot self-test. Regenerate
`big_gen.c` with `python3 gen.py big_gen.c` (or `make`) only when intentionally changing the test
shape; keep generated source in sync. Rebuild with the folder Makefile or CMake, run on host and board, and regenerate `big_gen.c` only intentionally; if size/address assumptions change, update the fixture comments and relevant docs.

Build with the folder Makefile or the image CMake flow, then run via `exec`/`spawn` on the relevant root (and as a guest where applicable), or through `./shell.sh --root arm|riscv --test` with the fixture seeded. After code/runtime changes, rerun the host gate and both board roots; update expected markers/counts only when behavior changes intentionally.
