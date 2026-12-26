---
title: "Board test harness and UART tooling"
subtitle: "mux.py, test-shell.py, xfer.py and term.py for automated and interactive board testing"
date: "21 December 2026"
---


# Board test harness and UART tooling

## What this folder contains

- `mux.py` — dynamic split-screen terminal multiplexer / PTY driver and its
  `--test` suite (dynamic windows, kill, SHM, keyboard, free-frame check).
- `test-shell.py` — automated interactive shell/FAT32/app/library/library
  suite.
- `xfer.py` — CRC32-verified file push/pull and one-command shell execution
  over UART.
- `term.py` — plain interactive serial terminal with exclusive port access. The Python tools are the host-side eyes and hands of the board: they frame/parse mux output, open PTYs, transfer FAT files with CRC checks, and run deterministic shell/mux test sequences over UART0.

The current implementation files in this folder are `mux.py`, `term.py`, `test-shell.py`, `xfer.py`. The files here form part of the kernel, portable test harness, app runtime, supervisor or board-automation layer and are built by CMake/Makefiles or the host compiler for the selected target/profile. Headers and mailbox/ABI definitions are shared across separately compiled ARM and RISC-V components, while host-only helpers obey the Linux shim rules.

## Why it exists

The target's visible interface is UART0 and the FAT32 microSD card. These
stdlib-only Python tools drive the real board exactly as a user would, making
bring-up, flashing verification and regression tests reproducible without
external Python packages. Because the target's only interactive interface is a serial port plus SD card, automation must speak the real protocol instead of simulating a shell; stdlib-only Python keeps the harness usable on any developer machine.

A single source tree must produce both root ISAs, guest execution on the other core, and portable host checks. Clear ownership of ABI headers, runtime files and test scripts prevents drift between compilers, supervisors and kernels; deterministic fixtures and scripts make failures reproducible on hardware.

## How to use it

The list of all the tests and test apps, what each does and how to run it (native,
guest, host): `docs/test_apps.md`.

Normally run the combined gate from the project root:
`./shell.sh --root arm --test` or `--root riscv --test` (use `--app` for
fixtures). To attach manually, use `./shell.sh --attach` or
`tests/rp2350-unix-mixt/term.py /dev/ttyACM0`. The scripts expect the shell
prompt (`rp2350-arm:/#` or `rp2350-riscv:/#`) and release the serial port on
exit; make sure no other terminal holds `/dev/ttyACM0`. Run the combined tests through `shell.sh --test`, or invoke scripts directly on the serial device; release the port before another tool uses it and update expected markers/counts when intentional behavior changes.

Build through the CMake presets, `shell.sh`, or the folder Makefile as appropriate. Run host tests for portable logic, then flash or reset the board with `./shell.sh` and validate with the boot self-test, `mux.py --test` and `test-shell.py`; when extending an ABI or mailbox contract, update all producers/consumers and documentation together.
