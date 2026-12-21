---
title: "Flash data-file mapping app (`fmap`)"
subtitle: "Tests sys_flash_map and mmap/mmap_rw views of FMAP.DAT"
date: "21 December 2026"
---


# Flash data-file mapping app (`fmap`)

## What this folder contains

`fmap.c` checks the flash data-file API: `sys_flash_map` returns an XIP
pointer to `FMAP.DAT`, while `sys_flash_mmap` / `sys_flash_mmap_rw` create
private VRAM views (read-only and copy-on-write). The boot test creates the
data file; `Makefile` builds the app. `fmap.c` exercises XIP mapping, read-only VRAM views and copy-on-write writable views of a flash data file, checking contents and isolation from the stored file.

The current implementation files in this folder are `Makefile`, `fmap.c`. The sources are fixture applications built as relocatable ELF apps (or standalone pushed apps) and exercised either on board through the shell/self-test or on Linux through the host shim. Each fixture defines `main()` or `app_entry` and reports failures through deterministic output and/or exit codes.

## Why it exists

Data files live in the flash app store and can be mapped into VRAM without
copying on read; writable views must be private per process. This fixture
checks sizes, contents, guard behavior and that writes do not alter the
stored file. The flash app store can expose data without copying on read while preserving per-process writable state; this fixture verifies size/offset handling and guard behavior for both mapping styles.

Isolated app fixtures let loader, runtime, MMU/swap, SMP and code-VMEM features be tested without making the kernel test code huge. Deterministic workloads and generated large fixtures cover both ordinary and edge-case sizes while keeping the test markers stable for automation and documentation.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/fmap`. On profiles with flash data
files enabled (WeAct / PSRAM board builds), run `fmap-arm.elf` or
`fmap-riscv.elf` after `FMAP.DAT` is present; the host shim also supports it
using an ordinary file. See `docs/new_app.md` for the file API. Build the fixture, ensure `FMAP.DAT` exists in the app store or host run directory, and execute it on enabled profiles or the Linux host gate; keep file-layout checks aligned with the store implementation.

Build with the folder Makefile or the image CMake flow, then run via `exec`/`spawn` on the relevant root (and as a guest where applicable), or through `./shell.sh --root arm|riscv --test` with the fixture seeded. After code/runtime changes, rerun the host gate and both board roots; update expected markers/counts only when behavior changes intentionally.
