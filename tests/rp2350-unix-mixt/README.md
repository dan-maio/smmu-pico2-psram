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
  suite, including paged and overlay checks when those fixtures are seeded.
- `xfer.py` — CRC32-verified file push/pull and one-command shell execution
  over UART.
- `term.py` — plain interactive serial terminal with exclusive port access.

## Why it exists

The target's visible interface is UART0 and the FAT32 microSD card. These
stdlib-only Python tools drive the real board exactly as a user would, making
bring-up, flashing verification and regression tests reproducible without
external Python packages.

## How to use it

Normally run the combined gate from the project root:
`./shell.sh --root arm --test` or `--root riscv --test` (use `--app` for
fixtures). To attach manually, use `./shell.sh --attach` or
`tests/rp2350-unix-mixt/term.py /dev/ttyACM0`. The scripts expect the shell
prompt (`rp2350-arm:/#` or `rp2350-riscv:/#`) and release the serial port on
exit; make sure no other terminal holds `/dev/ttyACM0`.
