---
title: "C++ shared-memory producer/consumer loop (ARM <-> RISC-V)"
subtitle: "Cross-ISA C++ shared-memory producer/consumer example and tests"
date: "21 December 2026"
---

# C++ shared-memory producer/consumer loop (ARM <-> RISC-V)

## What this folder contains

This folder contains the cross-ISA SHM example: `prod.cpp` implements the producer, `cons.cpp` the consumer, and `shm_cpp.h` defines the shared request/reply layout plus portable platform glue. Both sides are built as built-in ELF apps for the board and as Linux host binaries by the host gate, so the same protocol source runs on both targets.
The shared layout is small and explicit (sequence, request, reply and status fields in the `shmcpp` segment), which makes timing, timeout and clean-exit behavior easy to reason about across cores and ISAs.

## Why it exists

It demonstrates a realistic cross-ISA IPC pattern on top of named shared memory: an ARM producer and RISC-V consumer exchange numbered requests, test timeout replies and terminate cleanly when either side sends `'x'` or receives a kill signal.
Keeping the example host-buildable lets developers iterate on protocol/edge cases quickly while the board run verifies that the real SMMU shared-memory window, scheduler and mux terminal input behave the same way on both roots.

## How to use it

On the board, build/seed the two apps and run `spawn shm_cpp_prod-arm.elf shm_cpp_cons-riscv.elf` from the `--mux` shell; pressing `x` in either window should terminate both, and `shm rm shmcpp` cleans up a manually killed run. `test-shell.py` also exercises the success and short-timeout paths (the host gate also the `'x'` paths).
On Linux, run `make -C tests/rp2350-unix-mixt/host` and start `build/host/bin/shm_cpp_cons_riscv` plus `build/host/bin/shm_cpp_prod_arm` (optionally passing a timeout in milliseconds); type `x` on a real terminal to stop. After protocol changes, update both board scripts expectations and host tests together.

A portable C++ example of cross-ISA communication through the named shared
memory segment `shmcpp`:

- `shm_cpp_prod-arm.elf` — ARM single producer (`prod.cpp`)
- `shm_cpp_cons-riscv.elf` — RISC-V consumer (`cons.cpp`)

Both sources share `shm_cpp.h`, which builds either with libunix on the
RP2350 or with the Linux host shim (`host/unix_host.h`) under `#ifdef
__linux__`.

## Protocol

1. The producer opens `shmcpp`, optionally waits `argv[1]` ms (default 0),
   then loops publishing numbered requests (`req_seq` 1, 2, ...), one every
   `100 ms` after the previous reply.
2. The consumer opens `shmcpp` and loops waiting up to `argv[1]` ms
   (default 1000 ms) for the next request.
3. For each request the consumer publishes one reply:
   - `"ok, received"` if the request arrived in time;
   - `"!ok, not received"` if its short timeout expired first.
4. Both sides keep looping until `'x'` is sent or received on either side:
   - press `x` in the producer's mux window -> producer sends `"x"`, the
     consumer receives it and replies `"x"`, both exit;
   - press `x` in the consumer's mux window -> consumer replies `"x"`, the
     producer receives it and exits;
   - `kill` also stops them (`sys_should_stop`).
5. The last app out unlinks `shmcpp` (`shm rm shmcpp` cleans up a manually
   killed run).

## Build and run

CMake builds both built-in apps (selected by `--all`/`--apps`):

```sh
cmake --preset arm && cmake --build --preset arm
./shell.sh --root arm --flash --all
./shell.sh --root arm --mux
# rp2350-arm:/# spawn shm_cpp_prod-arm.elf shm_cpp_cons-riscv.elf
# type x in either the producer or consumer window to exit
```

On host Linux (type `x` on stdin of either process to exit; a real terminal
is switched to non-canonical mode so no RETURN is needed, and restored on
exit):

```sh
make -C tests/rp2350-unix-mixt/host
build/host/bin/shm_cpp_cons_riscv &
build/host/bin/shm_cpp_prod_arm
# timeout path: run the consumer alone, e.g. with timeout 200 ms:
build/host/bin/shm_cpp_cons_riscv 200
```
