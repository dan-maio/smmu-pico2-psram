---
title: "Big code, big data and shared libraries (`bigcpp`)"
subtitle: "A real C++ app with three shared libraries and 2 MB of VMEM data; native, guest and host Linux"
date: "22 December 2026"
---


# Big code, big data and shared libraries (`bigcpp`)

## What this folder contains

A C++ app written like a real one, in four parts, and three shared C++
libraries it imports from:

- `interp.cpp`, `scripts.cpp` — a small interpreter (lexer, parser, node
  classes with virtual `eval`) and the scripts it runs;
- `data.cpp` — 65,536 records (2 MB) in VMEM: fill, CRC-32 check, per-key
  totals, an external sort through VMEM;
- `text.cpp` — 256 KB of text in VMEM: word count, LZ round trip, SHA-256;
- `num.cpp` — FFT and LU solver checks;
- `main.cpp`, `bigcpp.h`, `bc.h`, `containers.h` — the driver, shared
  declarations and the app's own template containers;
- `lib/bcsha.cpp`, `lib/bclz.cpp`, `lib/bcmath.cpp` — the libraries
  (`bcsha-ISA.lib`, `bclz-ISA.lib`, `bcmath-ISA.lib`).

The app returns the number of failed checks (24 checks) and writes the
line `checks failed interp data text num total` (cycles) to `BCARM.TXT`,
`BCRV.TXT` or `BCHOST.TXT`.

## Why it exists

It tests the code/data rule of `docs/big_code_and_data.md` with real
code: the app and its libraries stay on the SD card until `exec` links them
into flash, big data lives in VMEM and is worked on in blocks, and the same
sources run natively, as a guest and on host Linux.

## How to use it

`make -C tests/rp2350-unix-mixt/bigcpp` builds the ARM and RISC-V files;
`shell.sh --all` builds and seeds them. The boot self-test runs the app
natively and as a guest, cold and cached (2 checks each); the shell command
`bench bigcpp-arm.elf 3` does the same by hand. On Linux it is part of
`make -C tests/rp2350-unix-mixt/host test`. Timings are in
`docs/big_code_and_data.md`.
