---
title: "Writing a new app for RP2350-UnixMixt"
subtitle: "Step by step: OPER (add/prod templates, C++), TPC (producer/consumer between two threads) and TPC-SPLIT (sender/receiver between two apps), built on their own and put on the SD card"
date: "16 December 2026"
---

# 1. What we build

An app is a program the shell loads from the SD card and runs with `exec`
or `spawn`. It is not part of the OS: you build it on its own, put the
`.BIN` file on the SD card's FAT32 partition, and run it. No reflash is
needed.

This guide builds three examples, from the simplest to the most involved.
Each comes as an ARM app and a RISC-V app from one source file:

| Example | Apps | What it shows | Section |
|---|---|---|---|
| **OPER** (C++) | `OPER.BIN`, `OPER-RV.BIN` | the smallest app: `add()` and `prod()` templates for `int` and `float`; ARM hard float vs RISC-V soft float | 3 |
| **TPC** (C) | `TPC.BIN`, `TPC-RV.BIN` | two threads of one process: producer/consumer through a mailbox | 4 to 10 |
| **TPC-SPLIT** (C) | `TSND.BIN`, `TRCV.BIN`, `TSND-RV.BIN`, `TRCV-RV.BIN` | two processes, any ISA pair: ping-pong through two mailboxes in shared memory | 12 |

They sit next to the other ARM/RISC-V app pair, the solvers:

```
tests/rp2350-unix-mixt/
  solver/      mat_arm.c, mat_rv.c, mat_common.h   (MAT-ARM.BIN, MAT-RV.BIN)
  oper/        oper.cpp, Makefile                  (OPER.BIN, OPER-RV.BIN)
  tpc/         tpc.c, Makefile                     (TPC.BIN, TPC-RV.BIN)
  tpc-split/   tpc_split.c, Makefile               (TSND*.BIN, TRCV*.BIN)
  calc/        calc.c, Makefile                    (CALC.BIN)
```

`calc/` is one more ARM-only sample, not covered step by step here: it maps
8 MB of virtual memory at `0x60000000`, sums floats on the FPU over 16 pages,
writes `/CALC.LOG` and returns `0x300 + asid`. Build it with `make` in its
folder, like the others.

All commands below run from the project folder `micro-os-tlb-smmu-elf/`, unless
a step says otherwise.

# 2. The rules every app follows

The OS loads a `.BIN` app as a flat block of bytes into the image area of a
process slot, at an address it only knows at run time. It then jumps to the
entry point. So the rules below hold for `.BIN` apps. A C++ `.ELF` app (ARM
root) lifts several of them: see Section 14.

| Rule | Why |
|---|---|
| A 16-byte header at offset 0: magic, entry offset, 2 reserved words (`upic_header_t` in `unix_abi.h`) | the loader checks the magic: `UPIC` = ARM, `URV3` = RISC-V. It tells native from guest by this word, not by the file name |
| The entry function `app_entry(const unix_api_t* sys, uint32_t arg)` right after the header (section `.text.app_entry`, entry offset 16) | the loader jumps to header + entry offset |
| Position-independent code (`-fPIC`), no libc (`-ffreestanding -nostdlib`) | the load address is not known, and there is no C library on the board |
| **No global or static variables.** The linker scripts discard `.data` and `.bss` | only code and constants (`.text`, `.rodata`) are in the `.BIN`. State lives on the stack or in memory you `mmap` |
| String literals and `const` tables are fine | they are in `.rodata`, inside the `.BIN` |
| C or C++. In C++: no exceptions, no RTTI, no global objects with constructors, no `new` / `delete`, no standard library (`-fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit`) | a flat `.BIN` has no C++ runtime: nothing runs constructors of globals, and nothing unwinds. A C++ `.ELF` app has globals, constructors, `new` / `delete` and virtual functions (Section 14) |
| Everything goes through `sys->...`: `puts`, `mmap`, `thread_create`, `sleep_ms`, `read_file`, `write_file`, `atomic_add`, ... (the table `unix_api_t` in `tests/rp2350-unix-lite/unix_abi.h`) | the syscall table is the only link to the OS |
| At most **16,383 bytes** | `exec` reads the file into the slot's 16 KB main stack first (the thread has not started yet), then copies it into the slot's image area (`proc_slot_t::image[]`, 24 KB, CMake `APP_IMAGE_KB`) |
| An 8.3 file name in upper case, e.g. `TPC-RV.BIN` | the board's FAT32 code reads only short names in the root folder |
| `arg` is always `0x42` from the shell | `exec` / `spawn` take no arguments |
| Check `sys->should_stop()` in long loops | that is how `kill` and Ctrl-C stop an app |

**Threads exist only for apps of the root's ISA.** A guest app, the one for
the other ISA, runs on Core 1 under the guest supervisor (`rv_sup` or
`arm_sup`), where `thread_create()` returns `-1`. A portable app must check
for this, as TPC does.

# 3. First example: OPER, add() and prod() templates (C++)

The smallest app: two C++ template functions, used for `int` and for
`float`. That's all it does.

| App | ISA | Floats done by |
|---|---|---|
| `OPER.BIN` | ARM Cortex-M33 | the **FPU** (hard float): `vadd.f32`, `vmul.f32` |
| `OPER-RV.BIN` | Hazard3 RISC-V | **software** (soft float, no FPU): libgcc's `__addsf3`, `__mulsf3` |

## 3.1 The source, `tests/rp2350-unix-mixt/oper/oper.cpp`

```cpp
#include "unix_abi.h"
#ifdef __riscv
#include "rv_bridge.h"                       // URV3_MAGIC
#define OPER_MAGIC URV3_MAGIC
#define TAG        "[OPER-RV] "
#else
#define OPER_MAGIC UPIC_MAGIC
#define TAG        "[OPER] "
#endif

// The header: magic (ISA) + offset of app_entry (16).
extern "C" __attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = { OPER_MAGIC, 16u, 0u, 0u };

template <typename T> T add  (T a, T b) { return a + b; }
template <typename T> T prod (T a, T b) { return a * b; }

extern "C" __attribute__ ((section (".text.app_entry"), used))
int app_entry (const unix_api_t* sys, uint32_t arg)
{
  volatile int   i1 = 3, i2 = 4;
  volatile float f1 = 1.5f, f2 = 2.25f;

  int   is = add (i1, i2);    // add<int>
  int   ip = prod (i1, i2);   // prod<int>
  float fs = add (f1, f2);    // add<float>:  ARM vadd.f32, RISC-V __addsf3
  float fp = prod (f1, f2);   // prod<float>: ARM vmul.f32, RISC-V __mulsf3

  sys->put_dec (TAG "add<int>(3, 4)              = ", (uint32_t)is);
  sys->put_dec (TAG "prod<int>(3, 4)             = ", (uint32_t)ip);
  sys->put_dec (TAG "add<float>(1.5, 2.25)  x1000 = ", (uint32_t)(fs * 1000.0f));
  sys->put_dec (TAG "prod<float>(1.5, 2.25) x1000 = ", (uint32_t)(fp * 1000.0f));

  return (is == 7 && ip == 12 && fs == 3.75f && fp == 3.375f) ? 0 : -1;
}
```

- **One source, two ISAs:** `__riscv` (set by the RISC-V compiler) selects
  the magic and the output tag.
- **The header and `app_entry`** are the two things every app needs
  (Section 2). `extern "C"` keeps the plain names; in C++, a `const` object
  would otherwise be local to its file.
- **The templates:** the compiler makes `add<int>`, `prod<int>`,
  `add<float>` and `prod<float>` from the argument types.
- **`volatile`:** without it, the compiler computes `3 + 4` and `1.5 * 2.25`
  at build time, and no addition would run on the board.
- **Output:** `sys->put_dec(prefix, n)` prints the prefix, an unsigned
  integer and a newline. There is no `printf`, so floats are shown ×1000.
- **Exit code:** 0 when all four results are right. `3.75` and `3.375` are
  exact in binary floating point, so `==` is a fair check.

## 3.2 Build it on its own

```sh
cd tests/rp2350-unix-mixt/oper
make
```

The `Makefile` is the same kind as the TPC one (Section 5), with `g++`:

```make
COMMON    = -Os -ffreestanding -nostdlib -fPIC -std=gnu++20 -Wall -Wextra \
            -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit ...
ARM_FLAGS = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 ...
RV_FLAGS  = -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 ...   (+ -lgcc)
```

- **`-mfloat-abi=hard -mfpu=fpv5-sp-d16`** (ARM): use the Cortex-M33's
  single-precision FPU.
- **no `f` in `-march`** (RISC-V): Hazard3 has no FPU, so every float
  operation becomes a call into **libgcc** (`-lgcc`), linked into the `.BIN`.
- **`-fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit`**:
  C++ without the parts that need a C++ runtime, which the board does not
  have.

## 3.3 Check it: hard float vs soft float

In `tests/rp2350-unix-mixt/oper`:

```sh
ls -l OPER.BIN OPER-RV.BIN
../../../xpacks/.bin/arm-none-eabi-objdump -d OPER.elf | grep -E "vadd.f32|vmul.f32"
../../../xpacks/.bin/riscv-none-elf-objdump -d OPER-RV.elf | grep -E "<__(addsf3|mulsf3)>"
```

What this build gives:

```
OPER.BIN      380 B
OPER-RV.BIN  3240 B

  42:  ee78 8aa7   vadd.f32  s17, s17, s15      <- add<float>: 1 FPU instruction
  58:  ee28 8a27   vmul.f32  s16, s16, s15      <- prod<float>

  4e:  2075        jal  fa  <__addsf3>          <- add<float>: a libgcc call
  56:  2575        jal  702 <__mulsf3>          <- prod<float>
```

The other `vmul.f32` / `__mulsf3` lines are the ×1000 for printing. The
integer versions are single instructions on both ISAs (`add` / `muls` on
ARM). The RISC-V app is about 8 times bigger because libgcc's soft-float
routines are inside it. Both are far below the 8 KB limit. Headers:
`43495055 00000010` (`UPIC`) and `33565255 00000010` (`URV3`). Section 6
has more checks.

## 3.4 Put it on the SD card and run it

```sh
./shell.sh --push tests/rp2350-unix-mixt/oper/OPER.BIN
./shell.sh --push tests/rp2350-unix-mixt/oper/OPER-RV.BIN
```

(or a card reader, `--app`, or `--all` at flash time; Section 7). Then in the
board shell:

```
exec OPER.BIN
wait
exec OPER-RV.BIN
wait
```

What to expect (the format comes from the source; it has **not yet been run
on the board**):

```
[OPER] add<int>(3, 4)              = 7
[OPER] prod<int>(3, 4)             = 12
[OPER] add<float>(1.5, 2.25)  x1000 = 3750
[OPER] prod<float>(1.5, 2.25) x1000 = 3375
  done   [pid=... cpus=... asid=...] OPER.BIN   (exit 0x0)
```

and the same with `[OPER-RV]` for `OPER-RV.BIN`. On the ARM root,
`OPER.BIN` runs natively and `OPER-RV.BIN` runs as a guest on Core 1. On the
RISC-V root it is the other way round.

## 3.5 Where `sys->put_dec` comes from: how apps use OS functions

OPER calls `sys->put_dec(...)`, but the app contains no `put_dec` code, and
it is not linked with the OS either. Every OS function an app uses works
the same way: through **one table of function pointers** that the OS hands
to the app when it starts.

### 3.5.1 The declaration: `unix_abi.h`

`tests/rp2350-unix-lite/unix_abi.h` declares the table `unix_api_t`:

```c
typedef struct unix_api
{
  void     (*puts) (const char* s);
  void     (*put_hex) (const char* prefix, uint32_t val);
  void     (*put_dec) (const char* prefix, uint32_t val);     /* line 49 */
  void*    (*mmap) (void* addr, size_t len, uint32_t prot, uint32_t flags);
  ...
  int      (*thread_create) (upic_thread_fn fn, uint32_t arg);
  ...
} unix_api_t;
```

`put_dec` is not a function here. It is a **field** of the struct that
holds the *address* of a function. The app includes this header, so it
knows the fields and their order, but it contains no code for them.

### 3.5.2 The table reaches the app as `sys`

The OS calls every app as `app_entry(sys, arg)`, and `sys` points to a
filled table. `sys->put_dec(prefix, n)` means: take the address in the
`put_dec` field of that table, and call it. The compiler makes this an
indirect call (a load of the field, then `blx` on ARM or `jalr` on
RISC-V). That is why an app needs no linking with the OS, and why the same
`.BIN` works on both roots and on any OS build.

### 3.5.3 Who fills the table: the native OS or the guest supervisor

| The app runs | `sys` points to | `sys->put_dec` is |
|---|---|---|
| natively (`OPER.BIN` on the ARM root, `OPER-RV.BIN` on the RISC-V root) | `g_unix_api`, `main.cpp:894` | `sys_put_dec()`, `main.cpp:669` |
| as a guest on Core 1 (`OPER-RV.BIN` on the ARM root) | the table of `rv_sup` | `rv_sys_put_dec()`, `tests/rp2350-unix-lite/rv_sup/rv_sup.c:319` |
| as a guest on Core 1 (`OPER.BIN` on the RISC-V root) | the table of `arm_sup` | `arm_sys_put_dec()`, `tests/rp2350-unix-mixt/arm_sup/arm_sup.c:627` |

The native OS fills its table in `main.cpp`:

```cpp
static const unix_api_t g_unix_api = {
  sys_puts, sys_put_hex, sys_put_dec, sys_mmap, ...   /* same order as unix_api_t */
};
```

and the native `put_dec` is:

```cpp
static void sys_put_dec (const char* p, uint32_t v)
{
  char buf[128];
  std::snprintf (buf, sizeof (buf), "%s%lu\n", p ? p : "", (unsigned long) v);
  mux_emit (current_proc_channel (), buf);   // to the app's terminal / window
}
```

It formats "prefix + number + newline" with the OS's `snprintf` (the OS has
a C library; apps do not), and sends the text to the app's own terminal
channel, which is its window in `--mux`.

A guest app runs on Core 1, outside µOS++. There, the guest supervisor gives
the app its own table, with the same fields in the same order. Most of its
functions forward the call to the OS on Core 0:

```c
static void rv_sys_put_dec (const char* p, uint32_t v)
{
  (void)rv_rpc (RV_RPC_PUT_DEC, (uint32_t)(uintptr_t)p, v, 0u, 0u, 0);
}
```

`rv_rpc` puts a request (`RV_RPC_PUT_DEC`, the pointer, the number) into
the mailbox between the cores, and the OS on Core 0 prints it the same way.
The app cannot tell the difference. A few functions do differ:
`thread_create` returns `-1` for a guest (no threads there, Section 9.9),
and `sleep_ms` / `yield` switch between the guest's slots on Core 1.

### 3.5.4 The OS functions an app can use

All of them are fields of `unix_api_t` (see `unix_abi.h` for the exact
types):

| Group | Functions |
|---|---|
| output to the app's terminal | `puts`, `put_hex`, `put_dec` |
| keyboard input from its window | `getc` (blocking), `getc_nonblock` |
| virtual memory | `mmap`, `munmap`, `mprotect`, `vmalloc`, `vfree`, `vread`, `vwrite` |
| files on the SD card (FAT32, 8.3 names) | `read_file`, `write_file` |
| threads and time | `thread_create`, `thread_join`, `sleep_ms`, `yield`, `cycles` |
| shared memory between apps | `shm_open`, `shm_close`, `shm_unlink`, `atomic_add` |
| who / where am I | `getpid`, `getcpu`, `getasid` |
| stopping | `should_stop` (`kill`, Ctrl-C) |

The order of the fields is part of the ABI: the app reads the n-th field,
whatever is stored there. A new OS function must therefore be added at the
**end** of `unix_api_t`, and of all three tables (`main.cpp`, `rv_sup.c`,
`arm_sup.c`), so that existing `.BIN` files keep working. Section 9 shows
the same mechanism for `sys->thread_create` in TPC, step by step.

# 4. Second example: TPC, two threads (step 1: the source)

TPC tests communication between two threads of one process:

- the **producer** (a worker thread) sends 10 strings of exactly
  **20 characters**: `PING-0001-FROM-CPU0!`, `PING-0002-FROM-CPU1!`, ...
  (the sequence number, then the CPU the producer ran on);
- the **consumer** (the main thread) receives each one, checks its length
  and sequence number, and prints it.

| File | ISA | Runs |
|---|---|---|
| `TPC.BIN` | ARM Cortex-M33 | natively on the ARM root (2 threads); as a guest on Core 1 of the RISC-V root (1 thread) |
| `TPC-RV.BIN` | Hazard3 RISC-V | natively on the RISC-V root (2 threads); as a guest on Core 1 of the ARM root (1 thread) |

Sections 4 to 10 go through TPC step by step. The source is
`tests/rp2350-unix-mixt/tpc/tpc.c`.

Only the main parts are shown here; the file has the complete code with
comments.

## 4.1 One source, two ISAs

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

## 4.2 The header and the entry point

```c
__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = { TPC_MAGIC, 16u, 0u, 0u };

__attribute__ ((section (".text.app_entry"), used))
int app_entry (const unix_api_t* sys, uint32_t arg) { ... }
```

The linker scripts (`apps/app.ld`, `apps_rv/app_rv.ld`) put `.upic_header`
at offset 0 and `.text.app_entry` at offset 16.

## 4.3 The mailbox: shared memory between the threads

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

## 4.4 The handshake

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

## 4.5 Two threads, or one when there are none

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

## 4.6 Output and exit code

Each received message prints one line:

```
[TPC] cons cpu=1 got #3 'PING-0003-FROM-CPU0!' len=20 OK
```

The last line is `[TPC] received 10/10 OK`. The app returns `0x20 + 10` =
**`0x2a`** when all 10 are right, and a negative code on an error. The shell
shows this code (`exit 0x2a`).

# 5. Step 2: build it on its own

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

# 6. Step 3: check the binary before using it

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

A wrong magic shows on the board as `exec: 'X' invalid header`. A bigger
file is refused: `exec: 'X' is too big`.

# 7. Step 4: put it on the SD card

There are three ways. Only the last one needs a reflash.

## 7.1 Over the serial line: `--push` (no reflash, no card removal)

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

## 7.2 With a card reader (no reflash)

1. Power the board off and take the micro-SD card out.
2. In the PC, partition 1 is an ordinary FAT32 file system. Copy
   `TPC.BIN` and `TPC-RV.BIN` into its root folder, with these upper-case
   8.3 names.
3. Leave partition 2 alone: it is the swap area, not a file system.
4. Unmount, put the card back and power the board on.

## 7.3 Built into the firmware: `--app` (reflash)

```sh
./shell.sh --root arm --app tests/rp2350-unix-mixt/tpc/TPC.BIN \
                      --app tests/rp2350-unix-mixt/tpc/TPC-RV.BIN
```

`shell.sh` passes the files to CMake (`EXTRA_APPS`). They go into the
image, and `main.cpp` writes them to the SD card at every boot. The boot log
lists them under `Installed apps (2):`. By default, `shell.sh` puts no app
on the card, so these two are the only ones. Add `--apps` for some built-in
apps too (README §7.7). Or use `--all`, which puts all apps there: the 16
built-in ones plus CALC, OPER, TPC and TPC-SPLIT (it runs their `make` itself):

```sh
./shell.sh --root arm --all        # Installed apps (27)
```

To make TPC a built-in app compiled with the OS instead, add it to
`BUILTIN_APPS` in `cmake/guest-apps.cmake`. That needs a few lines there,
because that list has two source kinds (`lite`, `mat`) and TPC would be a
third. `main.cpp` needs no change. The standalone way above is enough for a
test app.

# 8. Step 5: run it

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

# 9. How the OS runs TPC, and why `main.cpp` knows nothing about it

`main.cpp` is the OS; TPC is a separate program. A search for "tpc" in
`main.cpp`, `cmake/`, `CMakeLists.txt` and `shell.sh` finds nothing. The
shell finds the app only by the name you type (`exec TPC.BIN`). Still, TPC
gets real µOS++ threads. It works like Linux: the kernel does not know your
program, but your program asks the kernel for a thread, and the kernel's
general code makes one.

The link between the two is **one table of function pointers**.

## 9.1 Step 0: the table of OS functions (`main.cpp`, `g_unix_api`)

```cpp
static const unix_api_t g_unix_api = {
  sys_puts, ..., sys_thread_create, sys_thread_join, sys_sleep_ms, ...
};
```

This is a list of addresses of OS functions, in the order of `unix_api_t`
in `unix_abi.h`. Every app that starts gets a pointer to it: that is the
`sys` of `app_entry(sys, arg)`. When TPC writes `sys->thread_create(...)`,
it calls `sys_thread_create()` inside `main.cpp`. TPC does not need to know
where that function is; it reads the address from the table. That is how a
program built separately can use the OS.

## 9.2 Step 1: `exec TPC.BIN`: the OS starts the process (`proc_spawn()`)

`proc_spawn()` does the same for every app:

1. It reads `TPC.BIN` from the SD card into a free process slot: into its
   main stack first (`p->stack0`), then into its image area (`p->image`).
2. It checks the magic: `UPIC` (ARM) on the ARM root means native.
3. It creates one µOS++ thread for the process:
   ```cpp
   p->th[0] = new thread (p->name, proc_trampoline, p, attr);  // stack p->stack0
   tlb_uos_bind_thread (p->th[0], &p->space);
   ```
   - `new thread(...)` is an ordinary µOS++ thread. Its stack is `p->stack0`,
     a buffer in the process slot.
   - `tlb_uos_bind_thread` attaches the thread to the process's private
     virtual memory (`p->space`). From then on, when this thread touches an
     address like `0x60000000`, the soft MMU knows whose memory that is.

## 9.3 Step 2: the thread jumps into TPC (`proc_trampoline`)

The new thread first runs a small OS function, the *trampoline*. It works
out where `app_entry` is (slot address + 16, from the header) and calls it:

```cpp
int rc = entry (&g_unix_api, p->arg);   // = TPC's app_entry(sys, 0x42)
p->exit_code = rc;
```

Now TPC's code runs in thread `th[0]`: this is TPC's main thread, the
**consumer**. When `app_entry` returns, the trampoline keeps the return
value (`0x2a`), which the shell prints as `exit 0x2a`.

## 9.4 Step 3: TPC asks for a second thread (`sys_thread_create()`)

In `tpc.c`:

```c
int tid = sys->thread_create (producer_thread, (uint32_t)(uintptr_t)mb);
```

TPC passes two things: the address of its own function `producer_thread`,
and the mailbox address `mb`. Through the table, this lands in
`sys_thread_create()` in `main.cpp`, general code for any app:

```cpp
p->worker_fn  = fn;      // remembers: producer_thread (inside TPC)
p->worker_arg = arg;     // remembers: the mailbox address
p->th[1] = new thread ("upic-w", worker_trampoline, p, attr);  // stack p->stack1
tlb_uos_bind_thread (p->th[1], &p->space);   // the SAME memory as th[0]
return 1;                                    // tid = 1
```

- A second µOS++ thread, `th[1]`, with its own stack (`p->stack1`).
- It is bound to the **same** `p->space` as `th[0]`. This is the key line:
  both threads see the same memory, so the mailbox page TPC mapped at
  `0x60000000` is visible to both. That is how they talk.

## 9.5 Step 4: the second thread jumps into the producer (`worker_trampoline`)

```cpp
int rc = p->worker_fn (&g_unix_api, p->worker_arg);  // = producer_thread(sys, mb)
p->worker_rc   = rc;
p->worker_done = true;
```

The same idea as in 8.3: a small OS function calls the function TPC gave
it. Now two µOS++ threads run TPC code at the same time:

- `th[0]` runs `app_entry`: the consumer;
- `th[1]` runs `producer_thread`: the producer.

Neither is pinned to a core, so the µOS++ SMP scheduler may run them on
different cores. The wake-placement patch
(`patches/micro-os-plus-iii/0002-rtos-SMP-wake-placement-a-woken-thread-goes-to-an-id.patch`)
sends a thread that wakes up to an idle core. That is why the CPU numbers
in TPC's output can change from message to message.

## 9.6 Step 5: TPC waits for the producer (`sys_thread_join()`)

`sys->thread_join(1)` lands in `sys_thread_join()`:

```cpp
while (!p->worker_done) sysclock.sleep_for (1);  // until th[1] has finished
rc = p->worker_rc;                               // what producer_thread returned
tlb_uos_unbind_thread (p->th[1]);                // detach it from the memory
delete p->th[1];                                 // remove the µOS++ thread
return rc;
```

Then TPC prints `received 10/10 OK` and returns `0x2a`. Thread `th[0]` ends,
and the shell shows `exit 0x2a`.

## 9.7 Who knows what

| | Knows about TPC? | What it does |
|---|---|---|
| `main.cpp` (the OS) | **no** | loads any `.BIN` by the name typed; creates µOS++ threads for whoever calls `sys->thread_create` |
| `tpc.c` (the app) | knows only the table `sys` | asks for the thread and gives the OS its own function to run in it |
| the link | the table `g_unix_api`, passed to `app_entry` | |

"TPC has µOS++ threads" means: the threads are created by the OS, at TPC's
request, and they run TPC's functions. `main.cpp` holds only the general
mechanism.

## 9.8 Limits

- **2 threads per process:** `kMaxThreadsPerProc = 2` (`th[0]` + `th[1]`).
  While the worker is active, a second `thread_create` returns `-1`, and
  `thread_join` accepts only `tid = 1`.
- **4 processes at once:** the 4 slots; so at most 8 app threads.

## 9.9 As a guest: no µOS++ threads

`TPC-RV.BIN` on the ARM root, or `TPC.BIN` on the RISC-V root, is a guest:

1. `exec` sees the other magic.
2. The OS takes Core 1 out of the µOS++ scheduler (`cpu_online(1, false)`)
   and switches it to the other ISA.
3. The app runs there under the guest supervisor (`rv_sup` / `arm_sup`),
   which has its own small cooperative scheduler of process slots, and
   gets the supervisor's own `sys` table.
4. In that table, `thread_create` returns `-1`. So TPC takes its other
   path: producer and consumer alternate in one thread (Section 4.5).
5. When the app ends, Core 1 goes back to the root's ISA and is online in
   µOS++ again (`cpu_online(1, true)`).

# 10. Built independently, but not standalone

TPC is **built** independently of the OS (its own folder, its own
`Makefile`, loaded at run time), but it cannot **run** without the OS. It
is like a Linux program: compiled apart from the kernel, but it runs only on
Linux. In this guide, "independent" means "built separately and loaded at
run time", not "standalone".

To run on the bare RP2350 without the OS, TPC would miss everything it now
gets from `sys` and from the loader:

| TPC uses | Who provides it today | What a standalone (bare-metal) TPC would need itself |
|---|---|---|
| being started | the shell: `exec` reads the file from the SD card and jumps to `app_entry` | an RP2350 boot image: an `IMAGE_DEF` block for the bootrom, a vector table / reset code, linked to flash at a fixed address, flashed with OpenOCD |
| stack, `.data` / `.bss` | the OS gives each thread a stack in the process slot; apps have no globals | startup code that sets the stack pointer, copies `.data`, clears `.bss` |
| clocks | the OS set up the clocks and the PLL (250 MHz) at boot | clock / PLL setup |
| `sys->puts` | the OS's UART driver, routed to the app's window | its own UART driver (pins, baud rate) |
| `sys->mmap` at `0x60000000` | the soft MMU (`libtlb_smmu`): the address is virtual, backed by SRAM frames and SD swap | no virtual memory: the mailbox would be a plain array in SRAM |
| `sys->thread_create` / `thread_join` | the µOS++ SMP scheduler (two threads, on either core) | a scheduler, or start the second core directly (multicore launch, FIFO) and run the producer there |
| `sys->sleep_ms` | the µOS++ system clock | a timer |
| `sys->atomic_add` | the OS (atomic, through the soft MMU for VRAM) | hardware atomics (`LDREX`/`STREX` on ARM, `amoadd` on RISC-V) or an SIO spinlock |
| `sys->getcpu` | the OS | read the CPU ID register directly |
| `sys->should_stop` (kill, Ctrl-C) | the shell | nothing needed, or a button |
| choosing the ISA | the OS: native thread, or a Core 1 switch for the guest | separate images; the bootrom starts ARM or RISC-V from the image header |

A standalone version would therefore be a different program: a small
firmware of its own, not a `.BIN`. It would have its own startup, clock,
UART and multicore code, and you would have to flash it, replacing the OS.

That is what the OS saves you. An app contains only its own logic (TPC is
1.3 KB). Everything hardware-specific stays in `main.cpp`, µOS++ and
`libtlb_smmu`, written once for all apps. The other benefits follow from
that split: no reflash, several apps at once, private memory for each app,
and both ISAs from the same shell.

# 11. Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `exec: cannot read 'X' from FAT32` | not on the card, or the name is not 8.3 upper case: `ls` |
| `exec: 'X' invalid header` | not built with the app linker script, or not a `.BIN` from `objcopy -O binary`; check the header (Section 6) |
| the board faults or the app prints garbage | a global/static variable (discarded, its address points nowhere), or a libc call; keep state on the stack or in `mmap` memory |
| `[TPC] received 0/10 FAIL`, exit negative | a side gave up after 2 s; `ps` while it runs shows both threads |
| `TPC.BIN` replaced after a reboot | it was built into the firmware (`--app`); the flash copy is written at every boot |
| `--push` says the port is busy | another program has the serial port: quit `--mux`, `screen`, ... |

# 12. Third example: TPC-SPLIT, two processes

TPC talks between two **threads of one process**. TPC-SPLIT does the same
job between **two separate apps**, a sender and a receiver. They talk
through two mailboxes in a **named shared memory region**, and the pair can
be 2 ARM apps, 2 RISC-V apps, or 1 ARM + 1 RISC-V.

| | TPC | TPC-SPLIT |
|---|---|---|
| who talks | 2 threads of one process | 2 processes (2 apps) |
| memory | `sys->mmap` at `0x60000000`: private to the process, shared by its threads | `sys->shm_open("tpcs")`: a named region in the global SHM window (`0x6FF00000`), shared by every app that opens it |
| direction | producer -> consumer | ping-pong: PING sender -> receiver, PONG receiver -> sender |
| mailboxes | 1 | 2, one for each direction |
| ISAs | one app, one ISA | any pair: ARM+ARM, RV+RV, ARM+RV |
| µOS++ threads | 2 (native) | 1 per native app |

## 12.1 The files

```
tests/rp2350-unix-mixt/tpc-split/
  tpc_split.c   one source for the four apps
  Makefile      builds them on their own
```

| App | Role | ISA | Built with |
|---|---|---|---|
| `TSND.BIN` | sender | ARM | `-DTPCS_SENDER` |
| `TRCV.BIN` | receiver | ARM | |
| `TSND-RV.BIN` | sender | RISC-V | `-DTPCS_SENDER` |
| `TRCV-RV.BIN` | receiver | RISC-V | |

The same source gives all four: `__riscv` (set by the compiler) selects the
ISA, as in TPC, and `-DTPCS_SENDER` (set by the Makefile) selects the role.

## 12.2 The shared region and the two mailboxes

```c
typedef struct
{
  volatile uint32_t full;               /* 0 = empty, 1 = a message waits */
  volatile uint32_t seq;                /* round of the message */
  volatile char     msg[20 + 1];
} mbox_t;

typedef struct
{
  volatile uint32_t joined;             /* apps that opened the region */
  volatile uint32_t left;               /* apps that finished */
  mbox_t            mbox[2];            /* [0]: PING ->   [1]: <- PONG */
} shared_t;

shared_t* sh = (shared_t*)sys->shm_open ("tpcs", 4096, U_SHM_CREAT);
```

- **`shm_open` with `U_SHM_CREAT`**: the first app creates the 4 KB region
  "tpcs" (zero-filled), and the second one opens the same region. Both get
  the same address in the SHM window, whatever their ISA. With TPC's
  `mmap`, by contrast, each process gets its own private page.
- `joined` / `left` count the apps, changed with `sys->atomic_add`.
- A guest app (on Core 1) reaches the region through its supervisor, which
  passes `shm_open` on to the OS. It is the same region.

## 12.3 The ping-pong

Messages are 20 characters: kind, round, ISA (`ARM`, or `HZ3` for
Hazard3), CPU. For example `PING-0001-FROM-ARM-0` and
`PONG-0001-FROM-HZ3-1`.

```c
/* sender, round r */                     /* receiver, round r */
send    (mbox[0], "PING", r)              receive (mbox[0], "PING", r)  /* check */
receive (mbox[1], "PONG", r)  /* check */ send    (mbox[1], "PONG", r)
```

- `send` waits until the mailbox is empty, writes the 20 characters and the
  round, then publishes them with `atomic_add(&full, +1)`.
- `receive` waits until it is full, copies the message out, empties it with
  `atomic_add(&full, -1)`, then checks the length (20), the kind (`PING` /
  `PONG`) and the round. It prints one line per message.
- 10 rounds. The first wait allows 15 s, so you can start the second app
  later by hand; after that, 2 s.

## 12.4 Cleaning up

```c
last = atomic_add (&sh->left, 1) + 1 >= sh->joined;
sys->shm_close ("tpcs");
if (last)
  sys->shm_unlink ("tpcs");   /* the last app out removes the region */
```

The region stays while either app has it open. The last app to finish
removes it, so the next run starts with a new, zeroed region. If an app was
killed, the region and its counters stay: remove them with `shm rm tpcs`
before the next run. `shm` lists the regions.

## 12.5 Build and check

```sh
cd tests/rp2350-unix-mixt/tpc-split
make
```

The Makefile is the TPC one with four targets. The two sender targets add
`-DTPCS_SENDER`, and a pattern rule runs the right `objcopy` (`-RV` in the
name means RISC-V). Check the results as in Section 6:

| App | Size | Header |
|---|---|---|
| `TSND.BIN` | 1160 B | `43495055 00000010` (`UPIC`) |
| `TRCV.BIN` | 1164 B | `UPIC` |
| `TSND-RV.BIN` | 1244 B | `33565255 00000010` (`URV3`) |
| `TRCV-RV.BIN` | 1240 B | `URV3` |

`app_entry` is at `0x10` in all four, and there is no `.got`, `.data` or
`.bss`.

## 12.6 Put them on the SD card

The same three ways as in Section 7:

```sh
./shell.sh --push tests/rp2350-unix-mixt/tpc-split/TSND.BIN
./shell.sh --push tests/rp2350-unix-mixt/tpc-split/TRCV.BIN
./shell.sh --push tests/rp2350-unix-mixt/tpc-split/TSND-RV.BIN
./shell.sh --push tests/rp2350-unix-mixt/tpc-split/TRCV-RV.BIN
```

or copy them with a card reader, or build them in with `--app` (four times).

## 12.7 Run any pair

`spawn` starts several apps at once, in the background:

```
spawn TSND.BIN TRCV.BIN          # ARM + ARM
spawn TSND-RV.BIN TRCV-RV.BIN    # RISC-V + RISC-V
spawn TSND.BIN TRCV-RV.BIN       # ARM sender, RISC-V receiver
spawn TSND-RV.BIN TRCV.BIN       # RISC-V sender, ARM receiver
wait
```

| Root | ARM app | RISC-V app |
|---|---|---|
| ARM | native (µOS++ thread, either core) | guest on Core 1 (Hazard3) |
| RISC-V | guest on Core 1 (Cortex-M33) | native |

Two guest apps at once share Core 1 under the supervisor's cooperative
scheduler; `sleep_ms` in the waits hands it over. The two apps may also be
started one at a time (`exec TRCV.BIN`, then `exec TSND.BIN` within 15 s).

What to expect (the format comes from the source; it has **not yet been run
on the board**), for `spawn TSND.BIN TRCV-RV.BIN` on the ARM root:

```
[TSND] pid=7 cpu=0 shm 'tpcs' created, waiting for the other app
[TRCV-RV] pid=8 cpu=1 shm 'tpcs' opened
[TRCV-RV] cpu=1 got #1 'PING-0001-FROM-ARM-0' OK
[TSND] cpu=0 got #1 'PONG-0001-FROM-HZ3-1' OK
...
[TSND] 10/10 rounds OK
[TRCV-RV] 10/10 rounds OK
  done   [pid=7 ...] TSND.BIN   (exit 0x3a)
  done   [pid=8 ...] TRCV-RV.BIN (exit 0x4a)
```

Exit codes: `TSND` returns `0x30` + good rounds, and `TRCV` returns `0x40` +
good rounds, so `0x3a` / `0x4a` when all 10 are right; negative on an error.
In `--mux` mode, each app gets its own window.

## 12.8 Troubleshooting

| Symptom | Cause / fix |
|---|---|
| `0/10 rounds FAIL` after 15 s | the other app was not started (or has another name): `spawn` both, or start the second one within 15 s |
| both start but `#1 ... BAD`, or they hang | a region left by a killed run: `shm rm tpcs`, then start again |
| `shm_open failed` | the SHM window is full: `shm` lists the regions; `shm rm` the unused ones |
| two senders or two receivers started | each waits for a partner that never answers: start one `TSND*` and one `TRCV*` |

# 13. Your own app: the short version

1. Make a folder next to the others, e.g. `tests/rp2350-unix-mixt/myapp/`.
2. Copy a template into it: `oper/oper.cpp` + `oper/Makefile` (the
   smallest, C++), or `tpc/tpc.c` + `tpc/Makefile` (C, with threads). Rename
   the source and the names in the Makefile (`OPER.BIN` -> `MYAPP.BIN`,
   ...).
3. Keep the header and `app_entry`; write your code with `sys->...` only.
4. `make`, then check it (Section 6).
5. `./shell.sh --push MYAPP.BIN`, then `exec MYAPP.BIN` in the shell.

# 14. C++ .ELF apps: CPPDEMO (ARM root)

A `.BIN` app is a flat copy of its code: no globals, no constructors, no
`new`. An **`.ELF` app** is the compiler's relocatable object (a partial
link, `-r`). The OS loads it with SCL's `scl::reloc`
(`docs/cpp_apps_design.md`), so C++ works as usual. These are steps 1 and 2
of that design: native ARM apps on the ARM root, with exceptions and RTTI
(Section 14.7).

| | `.BIN` app | `.ELF` app |
|---|---|---|
| file | flat code + 16-byte header | ELF object (`-r`): sections, symbols, relocations |
| global variables (`.data`, `.bss`) | no | yes, in the slot |
| global objects with constructors / destructors | no | yes, run by the process's own thread |
| `new` / `delete`, `malloc` / `free` | no | yes, on the process heap (the rest of the slot) |
| virtual functions | no | yes |
| function-local statics | no | yes (guarded) |
| exceptions, RTTI | no | not yet (step 2) |
| roots | both (native or guest) | ARM root, native only (for now) |

## 14.1 The source

`tests/rp2350-unix-mixt/cppdemo/cppdemo.cpp` uses each of these:
- a global `tracer` object, whose constructor sets 42 and whose destructor
  prints;
- `g_table` (`.data`) and `g_zero` (`.bss`);
- three shapes behind an abstract class with virtual `area()` / `name()`,
  made with `new` and freed with `delete`;
- `new int[100]`;
- 100 rounds of 4 KB `new[]` / `delete[]` through a heap of about 23 KB,
  which only works if freed memory is reused;
- a function-local static.

`sys` is kept in a global (`g_sys`), so any function can print. The app
checks itself and returns the number of failed checks, so 0 means all is
right.

The entry is the same as for a `.BIN`: `extern "C" int app_entry (const
unix_api_t* sys, uint32_t arg)`. The loader finds it by name, so there is no
header.

## 14.2 Build

```sh
cd tests/rp2350-unix-mixt/cppdemo
make                                   # -> CPPDEMO.ELF
```

The flags (from its `Makefile`):

```text
arm-none-eabi-g++ -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
  -Os -ffreestanding -nostdlib -fno-pic -mlong-calls -std=gnu++20 \
  -fno-exceptions -fno-rtti -I$(SDK) \
  -r -Wl,--force-group-allocation -T$(SDK)/apps/app_elf.ld cppdemo.cpp -o CPPDEMO.ELF.full
arm-none-eabi-objcopy --strip-unneeded -R .comment -R .ARM.attributes \
  CPPDEMO.ELF.full CPPDEMO.ELF
```

- **`-r`:** a partial link; the output stays relocatable, and the OS does the
  final link at `exec`.
- **`-fno-pic -mlong-calls`:** plain code. The loader writes the real
  addresses into it, and calls into the OS go through a 32-bit address.
- **`app_elf.ld` and `--force-group-allocation`:** C++ puts every inline
  function and vtable in its own section, with a relocation section and a
  group each. CPPDEMO had 60 sections, and the loader takes at most 48. The
  script merges them into a few (14 for CPPDEMO), whatever the size of the
  app.
- **`objcopy --strip-unneeded -R .comment -R .ARM.attributes`:** removes
  what the loader does not use. That is the symbols no relocation names
  (local function names), and the two notes. The imports, `app_entry` and
  every symbol a relocation uses stay. The file shrinks 4,272 → 3,748 B for
  CPPDEMO and 5,444 → 5,056 B for CPPEH. The code and data placed in the
  slot are the same: only the file is smaller.
- Gone compared with a `.BIN`: `-fPIC`, `-fno-threadsafe-statics`,
  `-fno-use-cxa-atexit`, `objcopy` and the header.

## 14.3 Check it

```sh
B=../../../xpacks/.bin
$B/arm-none-eabi-readelf -h CPPDEMO.ELF | grep -E "Type|Machine|Number of section"
#   Type: REL (Relocatable file)   Machine: ARM   Number of section headers: 12
$B/arm-none-eabi-nm -u CPPDEMO.ELF       # what it imports from the OS
#   U __aeabi_atexit  U __cxa_guard_acquire  U __cxa_guard_release  U __dso_handle
#   U _ZdaPv  U _ZdlPvj  U _Znaj  U _Znwj
ls -l CPPDEMO.ELF                         # 3748 B; at most 16,383
```

Every name `nm -u` prints must be one the OS exports (`g_app_exports[]` in
`main.cpp`): `new` / `delete` in their forms, `malloc` / `free` / `calloc` /
`realloc`, `__aeabi_atexit` / `__cxa_atexit` / `atexit`, `__dso_handle`, the
`__cxa_guard_*` functions, `__cxa_pure_virtual`, `memcpy` / `memset` /
`memmove` / `memcmp` / `strlen` / `strcmp` and the `__aeabi_mem*` helpers.

## 14.4 Put it on the card and run it

Exactly as a `.BIN` (Section 7): `./shell.sh --push CPPDEMO.ELF`, or
`--app .../CPPDEMO.ELF`, or `--all`. Then, on the board:

```text
rp2350-arm:/# exec CPPDEMO.ELF
cppdemo: C++ .ELF app
global constructor: value = 42
.data: g_table[2] = 30
.bss: g_zero[3] = 7
square area = 16
rect area = 15
tri area = 12
virtual: total area = 43
new[]: sum 0..99 = 4950
heap reuse: 4 KB new[]/delete[] rounds = 100
function-local static: second id = 43
cppdemo: failed checks = 0
cppdemo: global destructor ran
cppdemo: global destructor ran
```

This output is from the loader code of `main.cpp` run under QEMU's
Cortex-M33 board (`mps2-an505`); it has not run on the RP2350 yet. The
destructor line appears twice: once for the global `tracer`, once for the
function-local static. The boot self-test runs it too, when `CPPDEMO.ELF` is
in the image (2 checks).

## 14.5 What `exec` does with an `.ELF` file

1. **Read:** the file goes into the slot's main stack (`p->stack0`, not used
   yet). It starts with `\x7fELF`, so it is an `.ELF` app. On the RISC-V
   root, or for a RISC-V object, `exec` refuses it for now.
2. **Load:** `reloc::load_no_init()` copies the sections into the slot's
   image area and zeroes `.bss`. It resolves each import against
   `g_app_exports[]`, then applies the relocations.
3. **Record:** the address of `app_entry`, the `.init_array` /
   `.fini_array`, and the heap: from the end of the last section to the end
   of the 24 KB area (about 23 KB for CPPDEMO).
4. **Run** in the process's thread: the constructors, then `app_entry`,
   then the destructors (the `atexit` list, then `.fini_array`, both in
   reverse order).

## 14.6 Errors

| Message | Cause / fix |
|---|---|
| `[scl] unresolved import: foo` + `an import the OS does not export` | the app uses something the OS does not give (`nm -u`): a libc or libstdc++ function. Write it yourself, or ask for it to be exported |
| `not a relocatable object (build it with -r)` | linked as an executable: build with `-r` |
| `too big for the slot (APP_IMAGE_KB), or too many sections` | the code, data and `.bss` don't fit in 24 KB, or it was built without `app_elf.ld` |
| `is too big (an app file is at most 16383 bytes)` | the file itself is too big (it includes symbols and relocations) |
| `is an ELF app for the other ISA` | a RISC-V `.ELF`: not supported yet (step 3) |
| `fatal: out of memory in operator new` | the process heap is full: the thread ends with -1. Use `sys->vmalloc` / `mmap` for big data |
| `fatal: pure virtual function called` | a call through a half-built or destroyed object |
| `fatal: uncaught C++ exception (std::terminate)` | a `throw` that no `catch` takes: the thread ends with -1; the OS and the other apps go on |
| `fatal: out of memory for a C++ exception` | a `throw` found the process heap full |

## 14.7 Exceptions and RTTI: CPPEH

`tests/rp2350-unix-mixt/cppeh/` (`cppeh.cpp` + `Makefile`) builds
`CPPEH.ELF` (5,056 B, stripped) with the same flags as CPPDEMO, except
`-fexceptions -frtti` in place of `-fno-exceptions -fno-rtti`. It checks
itself:

- `throw` / `catch` of an `int` and of a class, by reference;
- a throw through 6 frames, with the destructors of the local objects run
  on the way;
- `throw;` (rethrow) and `catch (...)`;
- an exception from a constructor under `new`: the memory is freed;
- a class derived from `std::exception`, caught as `std::exception`;
- RTTI: `dynamic_cast` (good and bad) and `typeid`.

The app carries only its unwind tables (`.ARM.exidx`, `.ARM.extab`); the
loader sorts the table and registers it. The rest is in the OS, once for
all apps; `nm -u CPPEH.ELF` shows what it imports (`__cxa_throw`,
`__gxx_personality_v0`, `__dynamic_cast`, `_ZTIi`, ...):

- the unwinder (libgcc) and the C++ runtime: the **full** `libsupc++`, as
  the newlib nano one is built without unwind tables (a `throw` could not
  leave `__cxa_throw`);
- three parts of it are replaced in `main.cpp`:
  - the exception state is per thread of each app (libsupc++ has one for
    the whole system), so two apps can throw at once on the two cores;
  - exception objects are allocated on the process heap, not the OS heap;
  - an uncaught exception ends only the app thread (`fatal: uncaught C++
    exception`), not the OS.

```
rp2350-arm:/# exec CPPEH.ELF
cppeh: C++ exceptions and RTTI in an .ELF app
throw/catch int: value = 17
throw through 6 frames, catch class: code = 42
destructors ran while unwinding: alive = 0
rethrow: value = 5
catch (...): caught = 1
exception in a constructor under new: value = 99
catch as std::exception, what() starts with m_: 1
dynamic_cast good/bad: 1 = 1
typeid of the dynamic type: 1 = 1
cppeh: failed checks = 0
```

This output is from the loader code of `main.cpp` under QEMU's Cortex-M33
board; the boot self-test runs it too, when `CPPEH.ELF` is in the image
(2 checks).

