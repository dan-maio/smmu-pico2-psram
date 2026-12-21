---
title: "Cross-process/multi-ISA mailbox app (`tpc-split`)"
subtitle: "Sender/receiver apps communicating over named SHM across processes and ISAs"
date: "21 December 2026"
---

# Cross-process/multi-ISA mailbox app (`tpc-split`)

## What it contains

`tpc_split.c` builds four ELFs: sender/receiver for ARM and RISC-V
(`tsnd-*`, `trcv-*`). The sender and receiver use two mailboxes in a 4 KB
named SHM region (`tpcs`), allowing any pair (ARM↔ARM, RISC-V↔RISC-V or
mixed ARM/RISC-V) on either root. `Makefile` builds all four.

## Why it exists

It verifies named SHM visibility across processes and ISAs, atomic flag
handshakes through the global SHM window, and guest execution/RPC paths when
one side is the opposite ISA on Core 1.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/tpc-split`; on the board use
`spawn tsnd-arm.elf trcv-riscv.elf` (or any supported pair) and watch the
PING/PONG output, then `kill`/`shm rm tpcs`. The boot/shell tests also spawn
pairs and check completion.
