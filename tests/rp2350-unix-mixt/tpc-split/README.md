---
title: "Cross-process/multi-ISA mailbox app (`tpc-split`)"
subtitle: "Sender/receiver apps communicating over named SHM across processes and ISAs"
date: "21 December 2026"
---


# Cross-process/multi-ISA mailbox app (`tpc-split`)

## What this folder contains

`tpc_split.c` builds four ELFs: sender/receiver for ARM and RISC-V
(`tsnd-*`, `trcv-*`). The sender and receiver use two mailboxes in a 4 KB
named SHM region (`tpcs`), allowing any pair (ARM↔ARM, RISC-V↔RISC-V or
mixed ARM/RISC-V) on either root. `Makefile` builds all four. One source builds sender and receiver ELFs for both ISAs; they exchange messages through two mailboxes in a named 4 KB SHM region, supporting mixed ARM/RISC-V pairs on either root.

The current implementation files in this folder are `Makefile`, `tpc_split.c`. The sources are fixture applications built as relocatable ELF apps (or standalone pushed apps) and exercised either on board through the shell/self-test or on Linux through the host shim. Each fixture defines `main()` or `app_entry` and reports failures through deterministic output and/or exit codes.

## Why it exists

It verifies named SHM visibility across processes and ISAs, atomic flag
handshakes through the global SHM window, and guest execution/RPC paths when
one side is the opposite ISA on Core 1. This tests cross-process named SHM, atomic flags across the global window and guest RPC paths in a scenario that mirrors real multi-app IPC rather than a single-process thread test.

Isolated app fixtures let loader, runtime, MMU/swap and SMP features be tested without making the kernel test code huge. Deterministic workloads and generated large fixtures cover both ordinary and edge-case sizes while keeping the test markers stable for automation and documentation.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/tpc-split`; on the board use
`spawn tsnd-arm.elf trcv-riscv.elf` (or any supported pair) and watch the
PING/PONG output, then `kill`/`shm rm tpcs`. The host gate runs a `tsnd`/`trcv` pair; the boot self-test and
`test-shell.py` do not. Build with the folder Makefile, spawn any sender/receiver pair from the shell, verify PING/PONG completion, then `kill`/`shm rm tpcs`; seed/run via board tests after IPC changes.

Build with the folder Makefile or the image CMake flow, then run via `exec`/`spawn` on the relevant root (and as a guest where applicable), or through `./shell.sh --root arm|riscv --test` with the fixture seeded. After code/runtime changes, rerun the host gate and both board roots; update expected markers/counts only when behavior changes intentionally.
