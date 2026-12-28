---
title: "Tests and test apps: what each one does and how to run it"
subtitle: "cortex-m33-pico2, branch nemotron"
date: "26 December 2026"
lang: en
---

# 1. The test suites

| Suite | Runs on | What it checks | How to run | Expected (PiZero, `--all`) |
|---|---|---|---|---|
| Host gate | Linux PC | every app and library built for Linux (`host/unix_host.h` maps the OS calls to POSIX), the loader's relocation and stream tests, `huge`, `bigcpp` | `make -C tests/rp2350-unix-mixt/host test` | 44 passed / 0 failed |
| Boot self-test | the board, at each boot | MMU, swap, SD card, frames; then the apps of sections 4 and 5, native and as guests (groups below) | `./shell.sh --root arm\|riscv --all` (or `--test`); the counters can be read over SWD | ARM 471, RISC-V 469, 0 failed |
| `mux.py --test` | PC, serial line | one terminal per app, shared memory, keyboard input to an app, `kill` | `./shell.sh --root arm --test` (runs it after the boot) | 19 / 19 |
| `test-shell.py` | PC, serial line | the shell commands (`ls`, `write`, `cat`, `rm`, `exec`, `wait`, `spawn`, `shm`, `kill`, `ps`, `free`, `vtest`), FAT32, the library apps, line editing; `--mat` adds the two 1000 × 1000 solvers | `./shell.sh --root arm --test`, or `./test-shell.py [--mat]` | 46 / 46 |

**Groups of the boot self-test** (`tests/rp2350-unix-lite/main.cpp`, `selftest_sys.hpp`). A group
whose apps are not on the card is skipped (`skip` counts it):

| Group | Apps it uses |
|---|---|
| flash code cache; a changed file or library; `lib ls`, `lib rm`; `exec -l` | `calc`, `alt`, `big`, libraries |
| flash data files | `fmap` |
| exec / wait, keyboard, a quiet app | `hello`, `quiet`, `case` |
| C++: globals, `new`/`delete`, exceptions, RTTI; the µOS++ API | `cppdemo`, `cppeh`, `uosapi` |
| libraries: shared, chains, cycles, callbacks, newlib, exceptions across libraries | `libs` apps |
| both ISAs; dual core; shared memory, also across ISAs; 3- and 4-app mixes; Core 1 switched 8+ times; `max_procs` apps at once | `oper`, `smp`, `prod`, `cons`, `vmem`, `case` |
| big code and data | `bigcpp` (native and guest, cold and cached) |
| faults and `kill -9`; stack overflow (both threads); a fault with the files' locks held (`oswrite`, `osfile`); bad pointers given to the OS, by a guest in user mode also valid ones that are not its own (`kputs`, `kwfile`) | `guard`, `files` |
| descriptors, redirection, pipes, between native and guest | `files` |
| user mode | `guard`, `files` |
| `maps`, two threads beside a guest, swap race, no memory written after it was freed | `guard`, the OS |

# 2. How to run an app

**Native or guest.** The ISA in the file name decides where an app runs:

| Root | `name-arm.elf` | `name-riscv.elf` |
|---|---|---|
| ARM (`./shell.sh --root arm`) | native: µOS++ threads, both cores | guest: Core 1, under `rv_sup` |
| RISC-V (`./shell.sh --root riscv`) | guest: Core 1, under `arm_sup` | native |

It is always the same shell command: `exec`, and the OS picks the way. A guest has one
thread (a second `sys_thread_create` returns -1); its stack is checked (overflow: -99); user mode for a guest, C and C++, also with libraries and a growing heap (`cppdemo-arm`, `cppeh-arm`, `eh-cppeh-ehx-arm` on the RISC-V root, `cppeh-riscv`, `eh-cppeh-ehx-riscv` on the ARM root; TLB-SMMU-MIXT.md 6.4).

**Shell commands** (in `./shell.sh`, or `./shell.sh --mux` for one window per app):

| Command | What it does |
|---|---|
| `exec [-u] [-l lib]... app.elf [args]` | starts an app; `-u` user mode (a guest: C, no libraries), `-l` chooses a library |
| `exec app.elf args > F.TXT`, `a.elf \| b.elf` | redirection and pipes, also between native and guest apps |
| `spawn a.elf b.elf ...` | starts several at once |
| `ps`, `wait`, `kill [-9] name\|pid\|all` | list, wait for the end, stop |
| `bench app.elf N` | runs it N times, cold then cached, with timings |

**Host.** Every app and library also builds and runs on Linux (`tests/rp2350-unix-mixt/host`):
`make -C tests/rp2350-unix-mixt/host test` runs the 44 host checks in seconds. Binaries are in
`build/host/bin`.

# 3. Which apps are on the SD card

| Group | On the card | How |
|---|---|---|
| Built-in (section 4) | always | in the OS image (`-DAPPS=all`, the default); written to the card at boot |
| Extra (section 5) | with `./shell.sh --all` or `--test` | built by `shell.sh`, put in the image (`EXTRA_APPS`), written at boot |
| `huge` | never by itself | `./shell.sh --app tests/rp2350-unix-mixt/huge/huge-arm.elf`, or `./shell.sh --push FILE` |
| Any other file | when pushed | `./shell.sh --push FILE` (`xfer.py`), then `exec FILE` |

The boot self-test runs most of them by itself: `./shell.sh --root arm|riscv --all`.
`--test` also runs `mux.py` and `test-shell.py` over the serial line.

# 4. Built-in apps (`tests/rp2350-unix-lite/apps`, `apps_rv`, `mixt/solver`, `mixt/shm_cpp`)

Each exists as `-arm` and `-riscv` unless said otherwise.

| App | What it does | How to use | Ends |
|---|---|---|---|
| `hello` | maps 4 MB at `0x60000000`, checks 12 pages, prints its arguments, writes `/HELLO.LOG` | `exec hello-arm.elf a b c` | by itself |
| `vmem` | maps 16 MB, writes and checks 36 pages 384 KB apart (more than the SRAM pool: they go to swap and back), `sys_vmalloc` | `exec vmem-riscv.elf` | `kill` |
| `smp` | two threads on both cores, each checks its half of 8 MB (a guest: main thread only) | `exec smp-arm.elf` | `kill` |
| `prod`, `cons` | a producer and a consumer of 1 KB checksummed frames through the named shared memory `ipc0` | `spawn prod-arm.elf cons-riscv.elf` (any pair) | `kill` |
| `case` | opens its own terminal, flips the case of each key | `exec case-arm.elf` in `--mux` | `kill` |
| `quiet` | no output (no terminal); checks 1 MB, writes `/XXX.TXT` | `exec quiet-riscv.elf` | 0x700 + its ASID |
| `mat-arm` | 1000 × 1000 Gaussian elimination on the FPU, 6.4 MB of VMEM | `exec mat-arm.elf` (minutes) | by itself |
| `mat-riscv` | 1000 × 1000 SOR solver, soft float | `exec mat-riscv.elf` (minutes) | by itself |
| `smp_mat_cpp_arm`, `smp_mat_cpp_rv` | two-thread C++ block solver, the same source as on Linux | `exec smp_mat_cpp_arm.elf` | by itself |
| `shm_cpp_prod-arm`, `shm_cpp_cons-riscv` | C++ request / reply through the shared memory `shmcpp`; `x` ends both | `spawn shm_cpp_prod-arm.elf shm_cpp_cons-riscv.elf`; optional argument: delay / timeout in ms | `x` |

# 5. Extra apps (`tests/rp2350-unix-mixt/*`, seeded by `--all`)

| App | ISA | What it does | How to use | Ends |
|---|---|---|---|---|
| `calc` | ARM | sums floats over 16 pages of an 8 MB array on the FPU, writes `/CALC.LOG` | `exec calc-arm.elf` | 0x300 + ASID |
| `oper` | both | C++ templates for `int` and `float`: hard float on ARM, soft float on RISC-V | `exec oper-riscv.elf` | 0 |
| `guard` | both | misbehaves on purpose: the fault must end only the app (`guard/README.md`) | `exec guard-arm.elf wild\|bus\|ill\|over\|tover\|tfault\|spin\|tspin\|sleep`; `atomic`, `thread`, `mem`, `heap`, `amo g\|h\|s\|c` return 0; user mode: `exec -u guard-arm.elf poke ADDR`, `spjump`, `spblk` | -11 (a guest -99), `kill -9` |
| `files` | both | descriptors, `read`/`write`/`lseek`, append, `unlink`, `pipe`, `errno`, `madvise` | `exec files-arm.elf`; filters: `gen N`, `upper`, `sum` (`files/README.md`) | failed checks |
| `tpc` | both | two threads, a mailbox in VMEM, `sys_atomic_add` | `exec tpc-arm.elf` on its own root (a guest runs the main thread only) | 0 |
| `tsnd`, `trcv` | both | sender and receiver through two mailboxes in the shared memory `tpcs` | `spawn tsnd-arm.elf trcv-riscv.elf` (any pair), then `shm rm tpcs` | PING/PONG done |
| `cppdemo` | ARM | global constructors and destructors, `new`/`delete`, virtual functions | `exec cppdemo-arm.elf` | PASS lines |
| `cppeh` | ARM, RISC-V | `throw`/`catch`, destructors while unwinding, RTTI, `.ARM.exidx` / `.eh_frame` | `exec cppeh-arm.elf`, `exec cppeh-riscv.elf`; a guest in user mode: `exec -u cppeh-arm.elf` (RISC-V root), `exec -u cppeh-riscv.elf` (ARM root) | 0 |
| `uosapi` | both | the µOS++ API from an app: clocks, mutexes, semaphores, event flags, queues, threads | `exec uosapi-arm.elf` / `uosapi-riscv.elf`, native only (each on its root); user mode: `exec -u` (no timer) | 0 |
| `fmap` | both | maps the flash data file `FMAP.DAT`: XIP, read-only and copy-on-write views | after `flash put FMAP.DAT` (the self-test does it): `exec fmap-arm.elf` | 0 |
| `big` | both | 1000 generated functions and a 16 KB table | `exec big-riscv.elf` | 0 |
| `bigcpp` | both | a real-sized C++ app: interpreter, 2 MB of records in VMEM, text, numbers; imports `bcsha`, `bclz`, `bcmath` | `exec bigcpp-arm.elf`, or `bench bigcpp-arm.elf 3` | 0 |
| `huge` | both | 8000 functions, 128 KB table: the streamed loader (not in `--all`) | `--app` or `--push`, then `exec huge-arm.elf` | 0 |

**Libraries** (`tests/rp2350-unix-mixt/libs`, `.lib` files for both ISAs, `docs/libraries.md`).
The loader finds them on the card by symbol. Their test apps:

| App | What it does |
|---|---|
| `sa` | C++ app on two shared C++ libraries (`shp`, and `shq`, which uses `shp`) |
| `sb` | C++ app on `shp` and the shared C library `shc` |
| `sh-cppsh` | a C++ library with a constructor, a vtable, `new`/`delete` |
| `shx` | `shc` mapped once for every process (fixed address), with per-process state |
| `cb` | the library `cbk` imports from the app |
| `nl` | an app on newlib (`libc-*.lib`): stdio with floats, files, `errno`, `exit` |
| `pc-prov-cons` | `cons` imports from `prov`, which the app never names |
| `myl-fmif-myl1-myl2` | library constructors, `printf`, `log` in libraries that import from the app |
| `cyc-fmif-c1-c2-cpp3` | libraries that import each other (one group), C++, floats, `malloc`/`new` |
| `eh-cppeh-ehx` | thrown in one library, caught in another; arguments `uncaught`, `oom` |
| `alt` | its exit code says which library was linked: `exec -l alt2-arm.lib alt-arm.elf` |

Run any of them with `exec NAME-arm.elf` or `NAME-riscv.elf`; each prints its checks and
returns the number that failed.

# 6. Not apps

`arm_sup`, `rv_sup` (the guest supervisors, copied to Core 1), `root-rv` (the RISC-V root's
linker script), `shared` (the headers between the OS and the supervisors), `host` (the Linux
shim and gate), `mux.py`, `test-shell.py`, `xfer.py`, `term.py` (host tools on the serial line).
