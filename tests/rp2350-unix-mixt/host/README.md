---
title: "Host-Linux portability gate"
subtitle: "Host shim, compile rules and test runner for portable apps/libraries"
date: "21 December 2026"
---

# Host-Linux portability gate

## What this folder contains

This folder is the Linux portability layer for the UnixLite app/runtime sources: `unix_host.h` maps the small libunix syscall API onto ordinary POSIX/pthreads facilities, `run_host_tests.py` builds and drives every portable fixture, and the `Makefile` compiles the same C/C++ sources into host binaries, shared `.so` libraries and test artifacts under `build/host/`.
The host shim is deliberately thin: VRAM becomes ordinary mmap memory, named SHM uses `shm_open`, atomics use GCC builtins, and flash data files are read from the current directory, so the algorithm and app-level checks can stay identical without pretending to emulate the RP2350 MMU or supervisors.

## Why it exists

Running portable fixtures on Linux catches compile errors, ABI mismatches, library-linking logic and algorithmic regressions in seconds, before spending minutes flashing and driving UART scripts on a board.
The gate also enforces the project rule that every app and library must remain host-buildable: UnixLite-only headers/macros are guarded with `#ifndef __linux__`, and target-only features either have a documented shim or remain board-only fixtures such as `paged/`.

## How to use it

Use `make -C tests/rp2350-unix-mixt/host` to build the host artifacts and `make -C tests/rp2350-unix-mixt/host test` to run the complete gate (currently 42 passed / 0 failed). Add new portable sources to the Makefile/runner, keep target and host check values identical, and document any board-only exception rather than silently weakening the host build.
Host output lives under `build/host/{bin,lib,obj,run}`; clean it with the normal build-directory cleanup, and remember the host gate is a portability/logic test, not a substitute for the real board `mux.py`/`test-shell.py` suites.

Every C/C++ app and library in this project must build and run on a hosted
Linux machine as well as on the RP2350. The rule follows the portable pattern
used in `tests/rp2350-unix-mixt/solver/smp_mat_cpp.cpp`:

- guard UnixLite-only includes with `#ifndef __linux__` / `#else` and include
  `host/unix_host.h` on Linux;
- guard shared UnixLite headers (for example `mat_common.h`'s
  `unix_abi.h`) the same way;
- wrap `UNIX_APP_NEEDS` in `#ifndef __linux__` (or use the empty host macro
  from `unix_host.h`);
- keep platform-specific checks/behavior in small `#ifdef __linux__` blocks
  (`insram`/`fmap` address windows, `uosapi`'s CPU/RTOS checks, etc.);
- keep the algorithm and test values identical on both sides.

## Build and run

```sh
make -C tests/rp2350-unix-mixt/host          # host apps, .so fixtures, test apps
make -C tests/rp2350-unix-mixt/host test     # build + run everything on Linux
```

Outputs go to `build/host/{bin,lib,obj,run}`. `run_host_tests.py` runs all
finite apps plus signal-terminated long-running apps, two-process SHM tests
(including the portable C++ ARM-producer / RISC-V-consumer `shm_cpp` loop
example, its short-timeout reply, and exit on `'x'` sent or received), the 1000x1000 C/C++ solvers (including the
portable C++ two-thread block solver built for ARM and RISC-V from the same
source), all library fixtures and every library test app, plus the
`huge` stream-reloc fixture (current gate: 42 passed, 0 failed).

The portable code-VMEM arena core (`tlb_smmu/code_vmem.c`) has its own
host test outside this gate:

```sh
make -C tests/code-vmem test   # 191 checks, 0 failed
```

The `UNIX_CODE_PAGED` fixtures (`tests/rp2350-unix-mixt/paged/`: `paged.c`
direct entry, `paged_main.c` normal libunix `main()`/crt0 with optional
`wait` mode for kill/arena-full tests, and Level-2A overlay base +
`overlay_a.c`/`overlay_b.c`; native and guest) are target/board-only loader tests (like `insram` for SRAM code); build them with
`make -C tests/rp2350-unix-mixt/paged all` and run them on the board with the
`code_arena_kb > 0` configuration as described in the top-level `README.md`
§7.5.1. They are not part of this host portability gate.

`host/unix_host.h` maps libunix on Linux:

- `mmap` ignores `MAP_FIXED` as a hint and adds `MAP_PRIVATE` when an app
  passes only `MAP_ANONYMOUS`;
- `sys_thread_create` / `sys_thread_join` use pthreads;
- `sys_shm_open` / `sys_shm_close` / `sys_shm_unlink` use POSIX
  `shm_open` + `mmap` (`/dev/shm/unixmixt_*`);
- `sys_atomic_add` uses `__atomic_fetch_add`;
- `sys_vread` / `sys_vwrite` use `memcpy`;
- `sys_should_stop` is set by `SIGINT`/`SIGTERM`;
- `sys_write_file` / `sys_read_file` translate 8.3 names (`HELLO   LOG`
  -> `HELLO.LOG`) and use the current directory;
- `sys_flash_map` / `sys_flash_mmap` / `sys_flash_mmap_rw` read ordinary
  files from the current directory (the host `fmap` test creates `FMAP.DAT`);
- libraries are hosted `.so` files built from the same fixture sources, with
  C++ exception libraries compiled with `-fexceptions -frtti`; `nl` links
  the host libc directly, while the target-only newlib syscall shim
  `libs/libc/sys.c` has an empty host branch.

The host shim is a portability/test aid, not an RP2350 virtual-memory
emulator; board tests remain `./shell.sh --root arm|riscv --test`.
