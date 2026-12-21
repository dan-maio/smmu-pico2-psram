---
title: "Flash data-file mapping app (`fmap`)"
subtitle: "Tests sys_flash_map and mmap/mmap_rw views of FMAP.DAT"
date: "21 December 2026"
---

# Flash data-file mapping app (`fmap`)

## What it contains

`fmap.c` checks the flash data-file API: `sys_flash_map` returns an XIP
pointer to `FMAP.DAT`, while `sys_flash_mmap` / `sys_flash_mmap_rw` create
private VRAM views (read-only and copy-on-write). The boot test creates the
data file; `Makefile` builds the app.

## Why it exists

Data files live in the flash app store and can be mapped into VRAM without
copying on read; writable views must be private per process. This fixture
checks sizes, contents, guard behavior and that writes do not alter the
stored file.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/fmap`. On profiles with flash data
files enabled (WeAct / PSRAM board builds), run `fmap-arm.elf` or
`fmap-riscv.elf` after `FMAP.DAT` is present; the host shim also supports it
using an ordinary file. See `docs/new_app.md` for the file API.
