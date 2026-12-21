---
title: "RISC-V µOS++ harness configuration override"
subtitle: "Caps RTOS dynamic memory and disables oversized RAM-disk tests on RP2350"
date: "21 December 2026"
---


# RISC-V µOS++ harness configuration override

## What this folder contains

`os-app-config.h` is selected ahead of µOS++'s default harness configuration
when building the RISC-V root. It includes the default file and then adjusts
RTOS dynamic-memory limits and removes test cases whose RAM disks do not fit
the RP2350's SRAM. The header overrides upstream µOS++ harness defaults for the RP2350 RISC-V build, capping dynamic RTOS memory and avoiding tests whose RAM disks exceed board SRAM.

The current implementation files in this folder are `os-app-config.h`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

The upstream µOS++ harness assumes a much larger dynamic arena. On the
RP2350, allowing those defaults causes `bad_alloc` before the scheduler
starts; capping the arena matches the board's real free-store budget while
keeping the rest of the upstream tests intact. Without these limits the upstream harness can allocate more memory than the RP2350 free store and fail before scheduling; the override keeps the harness meaningful while respecting real hardware budgets.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

It is picked up automatically through the include path for the RISC-V
presets. Modify only when the RISC-V kernel memory budget changes; keep the
values consistent with `unix_rv.ld` and the root documentation, then rebuild
and run the relevant host/board tests. It is included automatically by the RISC-V build include path; revisit only when the RISC-V memory budget changes and keep it consistent with the linker script and docs.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
