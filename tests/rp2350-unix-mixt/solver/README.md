---
title: "Numerical solver benchmark apps"
subtitle: "1000x1000 float solvers, SMP two-thread block solvers and shared matrix helpers"
date: "21 December 2026"
---

# Numerical solver benchmark apps

## What this folder contains

- `mat_arm.c` — ARM Cortex-M33 hard-FPU 1000×1000 blocked Gaussian
  elimination solver using 6.4 MB of VRAM (tile-per-page layout).
- `mat_rv.c` — Hazard3 RISC-V soft-float 1000×1000 iterative SOR solver,
  also sized to exercise swap and DMA.
- `mat_common.h` — shared matrix generation, checking and formatting logic
  guarded for host/target builds.
- `smp_mat_cpp.cpp`, `mat_common.h` include the two-thread 1000×1000 block solvers
  that run identically on Linux (pthreads) and on UnixLite (VRAM, swap, SMS).

## Why it exists

These are realistic CPU/FPU and virtual-memory loads for measuring PSRAM/SD
swap behavior, soft-float vs FPU performance, and SMP/multi-layer library
execution. They are also used by `mux.py`/`test-shell.py` `--mat` modes and
the host portability gate.

## How to use it

Build the host variants with `make -C tests/rp2350-unix-mixt/host` (or
`make -C tests/rp2350-unix-mixt/solver` where supported), and run the ELFs
on board with `exec mat-arm.elf`, `exec mat-riscv.elf`, or
`./shell.sh --mat`-style test flows. Expect long run times on hardware; the
1000×1000 problem intentionally stresses swap and memory throughput.
