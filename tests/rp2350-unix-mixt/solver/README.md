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
  that run identically on Linux (pthreads) and on UnixLite (VRAM, swap, SMS). The solver folder contains two 1000×1000 single-float benchmarks (ARM FPU and RISC-V soft-float) plus portable two-thread block solvers and shared matrix-generation/checking helpers.

The current implementation files in this folder are `mat_arm.c`, `mat_common.h`, `mat_rv.c`, `smp_mat_cpp.cpp`. The sources are fixture applications built as relocatable ELF apps (or standalone pushed apps) and exercised either on board through the shell/self-test or on Linux through the host shim. Each fixture defines `main()` or `app_entry` and reports failures through deterministic output and/or exit codes.

## Why it exists

These are realistic CPU/FPU and virtual-memory loads for measuring PSRAM/SD
swap behavior, soft-float vs FPU performance, and SMP/multi-layer library
execution. They are also used by `mux.py`/`test-shell.py` `--mat` modes and
the host portability gate. The working set is deliberately larger than SRAM so runs exercise swap/DMA/interrupt behavior as well as arithmetic and compiler code generation; the two-thread variants also stress SMP and VRAM atomics.

Isolated app fixtures let loader, runtime, MMU/swap, SMP and code-VMEM features be tested without making the kernel test code huge. Deterministic workloads and generated large fixtures cover both ordinary and edge-case sizes while keeping the test markers stable for automation and documentation.

## How to use it

Build the host variants with `make -C tests/rp2350-unix-mixt/host` (or
`make -C tests/rp2350-unix-mixt/solver` where supported), and run the ELFs
on board with `exec mat-arm.elf`, `exec mat-riscv.elf`, or
`./shell.sh --mat`-style test flows. Expect long run times on hardware; the
1000×1000 problem intentionally stresses swap and memory throughput. Build host variants through the host Makefile, run board ELFs via shell/self-test or test scripts, and allow long runtimes; changes to matrix layout must keep host and target checks identical.

Build with the folder Makefile or the image CMake flow, then run via `exec`/`spawn` on the relevant root (and as a guest where applicable), or through `./shell.sh --root arm|riscv --test` with the fixture seeded. After code/runtime changes, rerun the host gate and both board roots; update expected markers/counts only when behavior changes intentionally.
