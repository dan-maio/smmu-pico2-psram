# C++ shared-memory producer/consumer (ARM <-> RISC-V)

A portable C++ example of cross-ISA communication through the named shared
memory segment `shmcpp`:

- `shm_cpp_prod-arm.elf` — ARM single producer (`prod.cpp`)
- `shm_cpp_cons-riscv.elf` — RISC-V consumer (`cons.cpp`)

Both sources share `shm_cpp.h`, which builds either with libunix on the
RP2350 or with the Linux host shim (`host/unix_host.h`) under `#ifdef
__linux__`.

## Protocol

1. The producer opens `shmcpp`, optionally waits `argv[1]` ms (default 0),
   writes one request, and increments `req_seq`.
2. The consumer opens `shmcpp` and waits up to `argv[1]` ms (default 1000
   ms) for `req_seq` to appear.
3. The consumer writes and publishes its reply:
   - `"ok, received"` if the request arrived in time;
   - `"!ok, not received"` if its short timeout expired first.
4. The producer waits for the reply and prints it. The last app out unlinks
   the segment (`shm rm shmcpp` cleans up a manually killed run).

## Build and run

CMake builds both built-in apps (selected by `--all`/`--apps`):

```sh
cmake --preset arm && cmake --build --preset arm
./shell.sh --root arm --flash --all
./shell.sh --attach
# rp2350-arm:/# spawn shm_cpp_prod-arm.elf shm_cpp_cons-riscv.elf
# rp2350-arm:/# wait
```

On host Linux:

```sh
make -C tests/rp2350-unix-mixt/host
build/host/bin/shm_cpp_cons_riscv &
build/host/bin/shm_cpp_prod_arm
# timeout path: run the consumer alone, e.g. with timeout 200 ms:
build/host/bin/shm_cpp_cons_riscv 200
```
