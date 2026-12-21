---
title: "Code-VMEM paged and overlay fixtures"
subtitle: "Direct-entry, libunix, native/guest and Level-2A overlay test apps plus page-separated linker script"
date: "21 December 2026"
---

# Code-VMEM paged and overlay fixtures

## What this folder contains

- `paged.c` — minimal direct `app_entry` app (10 pages: 9 RX + 1 fixed page)
  linked page-separated for `UNIX_CODE_PAGED`.
- `paged_main.c` — normal libunix `main(argc, argv)`/crt0 app in the paged
  layout, with an optional `wait` mode for kill/arena-full tests.
- `overlay_main.c` — paged base app reserving an 8-page trailing overlay
  window (`.overlay_pages`); it loads overlay A, switches to B at the same
  window address, then reloads cached A.
- `overlay_a.c` / `overlay_b.c` — read-only `UNIX_CODE_OVERLAY` images with
  page-aligned helpers and a fixed `.rodata` tag; no writable data/imports.
- `app_elf_paged.ld` — partial-link layout with 4 KB function alignment and
  `.rodata` on a fresh page; `Makefile` builds all ten fixture ELFs.

## Why it exists

They prove demand-paged code really runs beyond the arena size: total logical
code across base + overlays exceeds the no-PSRAM 16-page arena (and exercises
the PSRAM 128-page arena), with fixed pages resident/pinned and RX pages
faulted in, evicted/refilled and verified by CRC. They also validate guest
code-fault RPCs and Flash-backed persistent entries.

## How to use it

`make -C tests/rp2350-unix-mixt/paged all`, then seed all ten with `--app`
on `./shell.sh --root arm|riscv --test` (see root `README.md` §7.5.1). The
boot self-test and `test-shell.py` check `PAGED OK`, `PAGED MAIN OK` and
`PAGED OVERLAY OK`. Keep `code_arena_kb > 0` and the layout rules in mind
when editing sources or the linker script.
