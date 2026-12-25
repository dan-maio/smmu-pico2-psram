---
title: "An app that misbehaves on purpose (`guard`)"
subtitle: "Faults, stack overflow and kill -9 must end the app, not the system"
date: "25 December 2026"
---

# `guard`

`guard.c` does one wrong thing per argument. The OS must end it, say why, take its
memory back and go on.

| Argument | What it does | Expected |
|---|---|---|
| `atomic` | two threads count in a global with `sys_atomic_add` | exit 0 |
| `mem` | bytes, halfwords and misaligned words in the window, the globals and the stack | exit 0 |
| `wild` | writes to an address of the window it never mapped | exit -11, a guest -99 |
| `bus` | reads an address with nothing behind it | the same |
| `ill` | runs an illegal instruction | the same |
| `over` | recurses until its stack is used up | -11; not run as a guest (no stack check there) |
| `tfault` | its second thread faults while the first one waits | -11, a guest -99 |
| `spin`, `tspin`, `sleep` | never ends and never asks if it should stop | `kill -9`: exit -9, in less than 1 s |

Build: `make -C tests/rp2350-unix-mixt/guard` (both ISAs). The boot self-test runs all of
it, native and guest, when the app is in the image (`--all`). By hand:
`exec guard-arm.elf over`.
