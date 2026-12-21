---
title: "Whole-app SRAM execution fixture (`insram`)"
subtitle: "Tests UNIX_CODE_IN_SRAM placement and absence of flash/PSRAM code caching"
date: "21 December 2026"
---

# Whole-app SRAM execution fixture (`insram`)

## What it contains

`insram.c` declares `.flags = UNIX_CODE_IN_SRAM`, so `exec` loads the whole
app into one block of the SRAM process pool instead of the flash code cache
or PSRAM fallback area. The app checks that its code/globals are in SRAM,
runs a small computation and reports failures. `Makefile` builds it.

## Why it exists

Some apps are latency-sensitive or must avoid flash cache/PSRAM. This
fixture verifies the loader branch that reserves a whole pool block, copies
and links there, and skips cache insertion.

## How to use it

Build with `make -C tests/rp2350-unix-mixt/insram` (or use the built-in
copy). On board run `exec insram-arm.elf` / `insram-riscv.elf`; the boot
self-test also checks it. On Linux the host test exercises the portable
address-window checks.
