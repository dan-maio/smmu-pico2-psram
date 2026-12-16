---
title: "Writing a new app for RP2350-UnixMixt"
subtitle: "Step by step: TPC.BIN / TPC-RV.BIN, a producer/consumer between two threads, built on its own and put on the SD card"
date: "16 December 2026"
---

# 1. What we build

An app is a program the shell loads from the SD card and runs with `exec`
or `spawn`. It is not part of the OS: you build it on its own, put the
`.BIN` file on the SD card's FAT32 partition, and run it. No reflash is
needed.

The example app tests communication between two threads of one process:

- the **producer** (a worker thread) sends 10 strings of exactly
  **20 characters**: `PING-0001-FROM-CPU0!`, `PING-0002-FROM-CPU1!`, ...
  (the sequence number, then the CPU the producer ran on);
- the **consumer** (the main thread) receives each one, checks its length
  and sequence number, and prints it.

The same source file gives two apps:

| File | ISA | Runs |
|---|---|---|
| `TPC.BIN` | ARM Cortex-M33 | natively on the ARM root (2 threads); as a guest on Core 1 of the RISC-V root (1 thread) |
| `TPC-RV.BIN` | Hazard3 RISC-V | natively on the RISC-V root (2 threads); as a guest on Core 1 of the ARM root (1 thread) |

Its source sits next to the other ARM/RISC-V app pair, the solvers:

```
tests/rp2350-unix-mixt/
  solver/     mat_arm.c, mat_rv.c, mat_common.h   (MAT-ARM.BIN, MAT-RV.BIN)
  tpc/        tpc.c, Makefile                     (TPC.BIN, TPC-RV.BIN)   <- new
```

All commands below run from the project folder `micro-os-tlb-smmu/`, unless
a step says otherwise.

# 2. The rules every app follows

The OS loads an app as a flat block of bytes into an 8 KB code slot, at an
address it only knows at run time. It then jumps to the entry point. So:

| Rule | Why |
|---|---|
| A 16-byte header at offset 0: magic, entry offset, 2 reserved words (`upic_header_t` in `unix_abi.h`) | the loader checks the magic: `UPIC` = ARM, `URV3` = RISC-V. It tells native from guest by this word, not by the file name |
| The entry function `app_entry(const unix_api_t* sys, uint32_t arg)` right after the header (section `.text.app_entry`, entry offset 16) | the loader jumps to header + entry offset |
| Position-independent code (`-fPIC`), no libc (`-ffreestanding -nostdlib`) | the load address is not known, and there is no C library on the board |
| **No global or static variables.** The linker scripts discard `.data` and `.bss` | only code and constants (`.text`, `.rodata`) are in the `.BIN`. State lives on the stack or in memory you `mmap` |
| String literals and `const` tables are fine | they are in `.rodata`, inside the `.BIN` |
| Everything goes through `sys->...`: `puts`, `mmap`, `thread_create`, `sleep_ms`, `read_file`, `write_file`, `atomic_add`, ... (the table `unix_api_t` in `tests/rp2350-unix-lite/unix_abi.h`) | the syscall table is the only link to the OS |
| At most **8192 bytes** | the size of the code slot (`proc_slot_t::code[]` in `main.cpp`) |
| An 8.3 file name in upper case, e.g. `TPC-RV.BIN` | the board's FAT32 code reads only short names in the root folder |
| `arg` is always `0x42` from the shell | `exec` / `spawn` take no arguments |
| Check `sys->should_stop()` in long loops | that is how `kill` and Ctrl-C stop an app |

**Threads exist only for apps of the root's ISA.** A guest app, the one for
the other ISA, runs on Core 1 under the guest supervisor (`rv_sup` or
`arm_sup`), where `thread_create()` returns `-1`. A portable app must check
for this, as TPC does.

# 3. Step 1: the source, `tests/rp2350-unix-mixt/tpc/tpc.c`

Only the main parts are shown here; the file has the complete code with
comments.

## 3.1 One source, two ISAs

```c
#include "unix_abi.h"
#ifdef __riscv
#include "rv_bridge.h" /* URV3_MAGIC */
#define TPC_MAGIC URV3_MAGIC
#define TPC_TAG   "[TPC-RV] "
#else
#define TPC_MAGIC UPIC_MAGIC
#define TPC_TAG   "[TPC] "
#endif
```

The compiler defines `__riscv` for RISC-V only, so the same file gives the
right magic and output tag for each ISA.

## 3.2 The header and the entry point

```c
__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = { TPC_MAGIC, 16u, 0u, 0u };

__attribute__ ((section (".text.app_entry"), used))
int app_entry (const unix_api_t* sys, uint32_t arg) { ... }
```

The linker scripts (`apps/app.ld`, `apps_rv/app_rv.ld`) put `.upic_header`
at offset 0 and `.text.app_entry` at offset 16.

## 3.3 The mailbox: shared memory between the threads

```c
typedef struct
{
  volatile uint32_t full;   /* 0 = empty, 1 = a message waits */
  volatile uint32_t seq;    /* sequence number of the message */
  volatile uint32_t stop;   /* consumer -> producer: give up */
  volatile char     msg[TPC_MSG_LEN + 1u];   /* 20 characters + '\0' */
} mbox_t;

mbox_t* mb = (mbox_t*)sys->mmap ((void*)0x60000000u, 4096u, U_PROT_RW,
                                 U_MAP_ANON | U_MAP_FIXED);
```

A global variable is not possible (rule 4), so the mailbox lives in one page
mapped at `0x60000000`. All threads of a process share its virtual address
space, so both threads see the same page.

## 3.4 The handshake

```c
/* producer */                         /* consumer */
wait until full == 0                   wait until full == 1
write msg[0..20], seq                  read msg, seq
atomic_add (&full, +1)   /* publish */ atomic_add (&full, -1)  /* empty */
```

Every change of `full` goes through `sys->atomic_add()`, and reads of it use
`atomic_add(&full, 0)`. The OS makes this call atomic and coherent across
both cores, and even across ISAs, in the VRAM window. The two threads may
run on different cores at the same time. The waits call `sys->sleep_ms(1)`,
so a waiting thread gives its core away, and they give up after 2 s.

## 3.5 Two threads, or one when there are none

```c
int tid = sys->thread_create (producer_thread, (uint32_t)(uintptr_t)mb);
if (tid >= 0)
  {
    /* consumer loop here, producer in the worker thread */
    ...
    sys->thread_join (tid);
  }
else
  {
    /* guest ISA: produce one, consume one, in this thread */
  }
```

The thread function gets `sys` from the kernel and the mailbox address as
`arg`. Nothing on the main thread's stack is shared.

## 3.6 Output and exit code

Each received message prints one line:

```
[TPC] cons cpu=1 got #3 'PING-0003-FROM-CPU0!' len=20 OK
```

The last line is `[TPC] received 10/10 OK`. The app returns `0x20 + 10` =
**`0x2a`** when all 10 are right, and a negative code on an error. The shell
shows this code (`exit 0x2a`).

# 4. Step 2: build it on its own

The folder has its own `Makefile`. It needs only the two xPack compilers
(`xpacks/.bin`, from `xpm install`), plus the ABI headers and linker scripts
of `tests/rp2350-unix-lite`. It does not use the OS's CMake build.

```sh
cd tests/rp2350-unix-mixt/tpc
make
```

```
.../arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
    -Os -ffreestanding -nostdlib -fPIC -std=gnu11 -Wall -Wextra
    -I../../../tests/rp2350-unix-lite -I../../../tests/rp2350-unix-lite/rv_sup
    -T../../../tests/rp2350-unix-lite/apps/app.ld -Wl,--build-id=none tpc.c -o TPC.elf
.../arm-none-eabi-objcopy -O binary TPC.elf TPC.BIN
.../riscv-none-elf-gcc -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 ...
    -T../../../tests/rp2350-unix-lite/apps_rv/app_rv.ld ... tpc.c -o TPC-RV.elf -lgcc
.../riscv-none-elf-objcopy -O binary TPC-RV.elf TPC-RV.BIN
```

What each step does:

1. **`gcc ... -T app.ld`** compiles and links the app into an ELF, laid out
   by the app linker script: header at 0, entry at 16, then code and
   constants. The flags are the same ones the OS build uses for its own apps
   (`cmake/guest-apps.cmake`).
2. **`objcopy -O binary`** turns the ELF into the raw bytes, the `.BIN`.
3. On RISC-V, **`-lgcc`** adds libgcc for operations that Hazard3 has no
   instruction for (e.g. float). TPC does not need any, so it adds nothing.

`make clean` removes the outputs. If the folder is somewhere else, give the
paths: `make SDK=/path/tests/rp2350-unix-lite XPACKS_BIN=/path/xpacks/.bin`.

# 5. Step 3: check the binary before using it

In `tests/rp2350-unix-mixt/tpc`:

```sh
od -A x -t x4 -N 16 TPC.BIN                           # the header
od -A x -t x4 -N 16 TPC-RV.BIN
../../../xpacks/.bin/arm-none-eabi-nm TPC.elf | grep app_entry
../../../xpacks/.bin/riscv-none-elf-nm TPC-RV.elf | grep app_entry
ls -l TPC.BIN TPC-RV.BIN                              # <= 8192 bytes
../../../xpacks/.bin/arm-none-eabi-objdump -h TPC.elf # sections
../../../xpacks/.bin/riscv-none-elf-objdump -h TPC-RV.elf
```

| Check | Expected (this build) |
|---|---|
| header of `TPC.BIN` | `43495055 00000010 00000000 00000000`: `UPIC`, entry at 16 |
| header of `TPC-RV.BIN` | `33565255 00000010 ...`: `URV3`, entry at 16 |
| `nm` | `00000010 T app_entry` in both ELFs |
| size | `TPC.BIN` 1312 B, `TPC-RV.BIN` 1448 B (limit 8192) |
| sections | `.header` + `.text` (ARM), `.upic` (RISC-V); no `.got`, `.data`, `.bss` |

A wrong magic shows on the board as `exec: 'X' invalid header`. A file
over 8 KB is cut short when loaded.

# 6. Step 4: put it on the SD card

There are three ways. Only the last one needs a reflash.

## 6.1 Over the serial line: `--push` (no reflash, no card removal)

The board runs and nothing else has the serial port open (quit `--mux` /
`--pty` first). Then:

```sh
./shell.sh --push tests/rp2350-unix-mixt/tpc/TPC.BIN
./shell.sh --push tests/rp2350-unix-mixt/tpc/TPC-RV.BIN
```

`xfer.py` sends the file with the shell's `rx` command, in 64-byte chunks
checked with CRC32. The board checks a CRC32 of the whole file, then writes
it to FAT32 under the same name. After the push, `shell.sh` opens the plain
terminal; `ls` shows the files. The limit is 16 KB per file, more than any
app.

## 6.2 With a card reader (no reflash)

1. Power the board off and take the micro-SD card out.
2. In the PC, partition 1 is an ordinary FAT32 file system. Copy
   `TPC.BIN` and `TPC-RV.BIN` into its root folder, with these upper-case
   8.3 names.
3. Leave partition 2 alone: it is the swap area, not a file system.
4. Unmount, put the card back and power the board on.

## 6.3 Built into the firmware: `--app` (reflash)

```sh
./shell.sh --root arm --app tests/rp2350-unix-mixt/tpc/TPC.BIN \
                      --app tests/rp2350-unix-mixt/tpc/TPC-RV.BIN
```

`shell.sh` passes the files to CMake (`EXTRA_APPS`). They go into the image
next to the built-in apps, and `main.cpp` writes them to the SD card at
every boot. The boot log lists them under `Installed apps (18):`. Use
`--apps` as well to keep only some built-in apps (README §7.7).

To make TPC a built-in app compiled with the OS instead, add it to
`BUILTIN_APPS` in `cmake/guest-apps.cmake`. That needs a few lines there,
because that list has two source kinds (`lite`, `mat`) and TPC would be a
third. `main.cpp` needs no change. The standalone way above is enough for a
test app.

# 7. Step 5: run it

In the board shell (`./shell.sh --attach`, or a window of `--mux`):

```
rp2350-arm:/# ls
rp2350-arm:/# exec TPC.BIN
rp2350-arm:/# wait
```

`exec` starts the app in the background, and the prompt comes back at once.
`wait` waits until it ends and prints its exit line. In `--mux` mode, the
app's output goes to its own window.

What to expect (the format comes from the source; it has **not yet been run
on the board**):

**On the ARM root, `exec TPC.BIN`** (native, two threads):

```
[TPC] pid=5 cpu=0: producer thread -> mailbox -> consumer
[TPC] cons cpu=1 got #1 'PING-0001-FROM-CPU0!' len=20 OK
[TPC] cons cpu=0 got #2 'PING-0002-FROM-CPU1!' len=20 OK
...
[TPC] cons cpu=1 got #10 'PING-0010-FROM-CPU0!' len=20 OK
[TPC] received 10/10 OK
  done   [pid=5 cpus=... asid=...] TPC.BIN    (exit 0x2a)
```

The two threads are not pinned, so the CPU numbers change from run to run.
Seeing both `0` and `1` shows that the producer and the consumer ran on
different cores.

**On the ARM root, `exec TPC-RV.BIN`** (guest on Core 1, one thread):

```
[TPC-RV] pid=6 cpu=1: producer thread -> mailbox -> consumer
[TPC-RV] no threads here (guest): one thread alternates
[TPC-RV] cons cpu=1 got #1 'PING-0001-FROM-CPU1!' len=20 OK
...
[TPC-RV] received 10/10 OK
```

Core 1 switches to Hazard3 for it and back to Cortex-M33 afterwards, as for
every guest app.

**On the RISC-V root** it is the other way round: `TPC-RV.BIN` has two
threads, and `TPC.BIN` runs as the guest with one thread.

Both at once, one native and one guest:

```
spawn TPC.BIN TPC-RV.BIN
wait
```

# 8. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `exec: cannot read 'X' from FAT32` | not on the card, or the name is not 8.3 upper case: `ls` |
| `exec: 'X' invalid header` | not built with the app linker script, or not a `.BIN` from `objcopy -O binary`; check the header (Section 5) |
| the board faults or the app prints garbage | a global/static variable (discarded, its address points nowhere), or a libc call; keep state on the stack or in `mmap` memory |
| `[TPC] received 0/10 FAIL`, exit negative | a side gave up after 2 s; `ps` while it runs shows both threads |
| `TPC.BIN` replaced after a reboot | it was built into the firmware (`--app`); the flash copy is written at every boot |
| `--push` says the port is busy | another program has the serial port: quit `--mux`, `screen`, ... |

# 9. Your own app: the short version

1. Make a folder next to the others, e.g. `tests/rp2350-unix-mixt/myapp/`.
2. Copy `tpc/tpc.c` and `tpc/Makefile` into it. Rename `tpc.c`, and the
   names in the Makefile (`TPC.BIN` -> `MYAPP.BIN`, ...).
3. Keep the header and `app_entry`; write your code with `sys->...` only.
4. `make`, then check it (Section 5).
5. `./shell.sh --push MYAPP.BIN`, then `exec MYAPP.BIN` in the shell.
