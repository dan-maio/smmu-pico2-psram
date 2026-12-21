---
title: "Test suites and board fixtures"
subtitle: "Overview of host tests, kernel/runtime sources, apps, libraries and board test scripts"
date: "21 December 2026"
---

# Test suites and board fixtures

## What this folder contains

- `code-vmem/` — host unit test for the portable executable-code arena core.
- `rp2350-unix-lite/` — the OS kernel, FAT driver, linker scripts, app ABI
  and the libunix runtime, plus the ARM/RISC-V built-in PIC apps and the
  guest supervisor sources.
- `rp2350-unix-mixt/` — the app and shared-library test corpus, the portable
  Linux host gate (`host/`), the paged/overlay fixtures (`paged/`), the
  counter-ISA supervisor sources (`arm_sup/`), shared mailbox headers and the
  Python board-test scripts (`mux.py`, `test-shell.py`, `xfer.py`, `term.py`).

## Why it exists

The OS combines hardware-specific paging/SMP behavior with portable loader
and runtime logic. The tests are layered accordingly: host tests catch
portability and core-logic bugs quickly, the boot self-test exercises both
roots on real hardware, and the UART scripts validate the interactive shell,
terminal multiplexer, shared memory and paged/overlay apps.

## How to use it

From the project root run `make -C tests/code-vmem test` and
`make -C tests/rp2350-unix-mixt/host test`. Build the paged fixtures with
`make -C tests/rp2350-unix-mixt/paged all`, then run `./shell.sh --root arm
--test` / `--root riscv --test` (with `--app` fixtures as needed). Individual
app folders build with their Makefiles; see each subfolder README.
