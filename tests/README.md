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
  Python board-test scripts (`mux.py`, `test-shell.py`, `xfer.py`, `term.py`). The test tree separates fast host verification (`code-vmem/`, portable apps and libraries) from target-only runtime checks (kernel self-test, paged/overlay fixtures, real hardware board suites).

There are no direct code files at this level; the code lives in the subfolders and their READMEs describe each responsibility. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

The OS combines hardware-specific paging/SMP behavior with portable loader
and runtime logic. The tests are layered accordingly: host tests catch
portability and core-logic bugs quickly, the boot self-test exercises both
roots on real hardware, and the UART scripts validate the interactive shell,
terminal multiplexer, shared memory and paged/overlay apps. A layered test strategy catches pure logic/portability bugs on Linux while reserving UL/MMU/supervisor/Flash-store behavior for the board; shared fixture sources keep the host and target checks aligned.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

From the project root run `make -C tests/code-vmem test` and
`make -C tests/rp2350-unix-mixt/host test`. Build the paged fixtures with
`make -C tests/rp2350-unix-mixt/paged all`, then run `./shell.sh --root arm
--test` / `--root riscv --test` (with `--app` fixtures as needed). Individual
app folders build with their Makefiles; see each subfolder README. Use the host gates first after edits, then build the paged fixtures and run `./shell.sh --root arm|riscv --test`; when adding tests, follow the existing fixture names/markers so scripts and documentation remain accurate.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
