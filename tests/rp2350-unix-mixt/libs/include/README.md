---
title: "Shared library interface headers"
subtitle: "Common ABI declarations shared by the firmware-interface and library fixtures"
date: "21 December 2026"
---

# Shared library interface headers

## What this folder contains

`fm-iface.h` defines the `FmInfo` struct and trace/data symbols exported by the firmware test interface and consumed by loadable libraries. Kept separate so all fixture sources agree on struct layout and symbol signatures.

## Why it exists

The loader and library fixtures are intentionally split into small libraries so
relocations, initialization order, shared data, imports from main and C++
runtime features can be tested independently.

## How to use it

The library is built by the parent `../Makefile` (or by the host gate as a
`.so`) and consumed by the library test apps in `../`. Run the full board
`test-shell.py` suite or `make -C tests/rp2350-unix-mixt/host test`; keep
source changes compatible with both target ELF linking and the Linux host
shim.
