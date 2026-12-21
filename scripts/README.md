---
title: "Repository helper scripts"
subtitle: "Dependency checkout and microSD swap-card preparation scripts"
date: "21 December 2026"
---

# Repository helper scripts

## What this folder contains

- `clone-deps.sh` fetches the µOS++ IIIe SMP packages required by the CMake
  build into `build/xpacks/@micro-os-plus/...`, mirroring the project's
  package layout.
- `format-sdcard.sh` prepares a microSD card with an MBR layout: a FAT32
  first partition for apps, libraries and data, and a raw second partition
  used by the TLB swap backend as cold swap.

## Why it exists

The source tree is intentionally small and does not vendor the µOS++ kernel
or toolchain dependencies; `clone-deps.sh` makes a fresh checkout bootstrappable.
The microSD raw swap partition is a hard runtime contract (the SD backend
discovers it from the MBR), so formatting it by hand is error-prone.

## How to use it

Run `scripts/clone-deps.sh` once after cloning (or let the documented build
steps fetch dependencies). Use `scripts/format-sdcard.sh` only on the target
card after checking the device name: it destroys the selected card's existing
partition table. Both scripts print usage/help and paths; the card must be
inserted and unmounted before formatting.
