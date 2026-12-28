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
| `thread` | as `atomic`, but the second thread must start | exit 0; 2 if it could not |
| `mem` | bytes, halfwords and misaligned words in the window, the globals and the stack | exit 0 |
| `heap` | `malloc`, `calloc`, `realloc` (the heap grows), `free`; an `atexit` function writes `GUARD.AX` | exit 0 |
| `wild` | writes to an address of the window it never mapped | exit -11, a guest -99 |
| `bus` | reads an address with nothing behind it | the same |
| `ill` | runs an illegal instruction | the same |
| `over` | recurses until its stack is used up | -11, a guest -99 |
| `tover` | its second thread does, the first one sleeps | the same |
| `tfault` | its second thread faults while the first one waits | -11, a guest -99 |
| `spin`, `tspin`, `sleep` | never ends and never asks if it should stop | `kill -9`: exit -9, in less than 1 s |

In user mode (`exec -u`; native apps, and guests with -99) it also tries what an app without privilege must not
do. `ADDR` is a hexadecimal address that is not the app's; each one must end the app with -11:

| Argument | What it does |
|---|---|
| `peek ADDR`, `poke ADDR` | reads it, writes to it |
| `osread`, `osvread`, `osadd ADDR` | has the OS write to it |
| `oswrite ADDR` | has the OS read it |
| `osfile ADDR` | the same, 1 KB, straight to the card; privileged (`exec guard-arm.elf osfile 30000000`), it must end with -11 and the files work after it |
| `svc ADDR` (ARM), `ecall ADDR` (RISC-V) | its own way into the OS |
| `priv ADDR` | tries to get privilege, then writes to it |
| `sp ADDR` | calls the OS with its stack pointer there |
| `spjump` | moves its stack pointer 64 KB down, below its stack, and loops: the switch or a fault must see it (RISC-V root: `user_floor`) |
| `spblk` | moves its stack pointer 40 bytes above the start of a new heap block (ARM root): the switch must not save below the block |

`amo g`, `amo h`, `amo s`, `amo c` (user mode too) do one atomic add on its global, its heap,
its stack, and on its global after a system call; exit 0 if the value is right. On RISC-V
the app is built without atomics (`rv32imc`): this is a call of `__atomic_fetch_add_4`, which
`rv_sup` (guest) or the kernel (native, RISC-V root) does for it.

Build: `make -C tests/rp2350-unix-mixt/guard` (both ISAs). The boot self-test runs all of
it, native and guest, when the app is in the image (`--all`). By hand:
`exec guard-arm.elf over`, `exec -u guard-arm.elf poke 20070ffc`.
