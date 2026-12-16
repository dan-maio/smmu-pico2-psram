---
title: "Bigger and more apps: code in PSRAM and flash, variable-size slots (design)"
date: "16 December 2026"
---

# 1. Goal

Today an app lives entirely in a fixed SRAM slot: a 24 KB image area
(code, data, `.bss`, heap), a 16 KB main stack and a 4 KB second-thread
stack, 4 slots, 186 KB of SRAM. So an app's code is at most about 20 KB,
its file at most 40,959 B, and at most 4 apps run, although the board has
16 MB of flash, 8 MB of PSRAM and a 256 MB virtual window.

The choices (decided):

1. **Flash holds the apps' code, as an automatic cache.** The first `exec`
   of an app (or of a changed file) links its code for a flash address and
   writes it there; every later `exec` runs it straight from flash, with no
   loading, across reboots. Flash is written only when an app is new or
   changed: a rare event.
2. **PSRAM stays the swap tier** (7 MB, unchanged). Only the free 512 KB
   below it is used: a small code area for an app while it is not (yet) in
   flash, and the globals of the apps whose code is in flash.
3. **Flash in the VRAM machinery:** a data file kept in flash can be mapped
   into an app's virtual memory, read-only; a page is filled from flash when
   first touched, and simply dropped when evicted (no swap write).
4. **Variable-size slots:** each process takes from one SRAM pool only what
   it needs (stack, heap), instead of a fixed 44 KB; more processes run.

Nothing here is implemented yet. Section 11 lists what the OS finds out by
itself (no probe needed), and Section 12 the questions still open.

# 2. Facts this design rests on (checked in the code)

| Fact | Where |
|---|---|
| Both roots run the kernel from flash (XIP): `main` and `proc_spawn` are at `0x1000xxxx`; only `libtlb_smmu` is copied to SRAM. (Some docs say the ARM root runs from SRAM: only true of the MMU code.) | `unix.ld`, `unix_rv.ld`; `nm` of both builds |
| The kernel image takes about 460 KB of flash (`0x10000000`–`0x10073000`, all 27 apps built in). OpenOCD's `program` erases only the sectors it writes, so flash above the image survives a reflash. | `objdump -h`; `shell.sh` (`program $ELF verify`) |
| PSRAM (8 MB, QMI chip select 1) is mapped at `0x11000000` (cached) and `0x15000000` (uncached). Used today: 0–512 KB the L2 page tables (cached alias), 1–8 MB the 7 MB swap tier (uncached alias, DMA). 512 KB–1 MB is free, except `sdbench`'s scratch at `0x150E0000`. | `tlb_smmu/src/ports/rp2350_uos_smp.cpp` |
| Apps run privileged (ARM: MPU with `PRIVDEFENA`; RISC-V: M-mode, PMP entry 1 is RWX for all memory). Code may run from PSRAM or flash without protection changes. | `tlb_mpu.c`, `tlb_pmp_rv.c` |
| VRAM (`0x60000000`) is emulated: every load / store traps (about 2 µs). It can hold data but never code. | `tlb_emulate.c`, `tlb_emulate_rv.c` |
| `libtlb_smmu` already maps a direct ROM / flash pointer into VRAM (`TLB_MAP_DIRECT`, `TLB_SRC_DIRECT`): a fault copies the 4 KB page from the source into a frame; a clean page is dropped on eviction (only dirty pages are written back); a write to a private mapping is copy-on-write. | `posix.h`, `tlb_vma.c`, `tlb_core.c` (fill, `evict`) |
| No flash-write code exists in the project. | `grep` |
| `kMaxProcs` = 4, `RV_MAX_TASKS` = 4 (mailbox at `0x2007F000`, 1 KB), 8 terminal channels, 16 address spaces (`TLB_MAX_SPACES`). | `main.cpp`, `guest_bridge.h`, `rv_bridge.h`, `tlb_smmu.h` |
| A process's threads take their stacks from the slot (`th_stack_address`); a guest's stack top is passed in its task slot. Any address works. | `main.cpp` |

## 2.1 Flash and PSRAM at the same time

Flash (chip select 0) and PSRAM (chip select 1) share one controller, the
QMI, and one 16 KB XIP cache.

- **Reading both is fine**, and is done today: the kernel's code comes from
  flash while the page tables are read from PSRAM.
- **Writing flash is the problem.** pico-sdk's `flash_range_erase` /
  `flash_range_program` (`hardware_flash/flash.c`) show the sequence the
  RP2350 needs:
  1. clean the XIP cache (`xip_cache_clean_all`): dirty PSRAM lines would
     otherwise be lost by the cache flush that follows;
  2. save the QMI settings of chip select 1 (PSRAM): the ROM's
     `flash_exit_xip` resets the QMI to a slow, plain configuration;
  3. ROM `connect_internal_flash`, `flash_exit_xip`, then
     `flash_range_erase` or `flash_range_program`, then
     `flash_flush_cache`;
  4. bring flash back to its fast read mode and restore PSRAM's settings.

  From step 1 to step 4, **nothing may read flash or PSRAM**: not the other
  core, not an interrupt handler in flash (µOS++'s are), not the swap DMA,
  not an app whose code is in PSRAM. The routine itself must run from SRAM.
- **Durations** (typical for a 16 MB QSPI NOR flash; the exact chip's
  datasheet to be checked): erasing a 4 KB sector about 45 ms (up to
  400 ms), programming a 256 B page about 1 ms. During an erase the whole
  board is frozen; the UART's 32-byte receive FIFO overflows after about
  3 ms at 115200 baud, so typed input can be lost.

**Consequence:** flash is written rarely: when an app is new or its file
changed (the code cache, Section 6.2), and by `flash put`; never on the
`exec` of an app already cached; and in small steps with the system running
in between.

# 3. The new memory picture

```text
 SRAM (520 KB)        kernel .data/.bss, µOS++ heap, stacks
                      + the PROCESS POOL (variable-size slots)   <- stacks, heaps (+ globals of loaded apps)
                      + guest supervisor, mailbox (top)

 PSRAM (8 MB)   0x11000000  L2 page tables            512 KB   (as today)
                0x11080000  APP AREA                  512 KB   (new, in the free gap)
                              code of apps not in flash, globals of apps in flash
                0x11100000  swap tier                 7 MB     (as today)

 Flash (16 MB)  0x10000000  kernel image              ~0.5 MB  (OpenOCD)
                0x10400000  APP STORE                 12 MB    (new: the code cache, data files)

 VRAM (256 MB)  0x60000000  per-process virtual memory: big data (as today),
                            and read-only views of data files in flash (new)
```

Where each part of an app goes:

| Part | app in the flash cache (normal case) | app loaded (not in flash) |
|---|---|---|
| code (`.text`), constants (`.rodata`), `.ARM.exidx` | flash, in place | PSRAM app area |
| `.data`, `.bss`, `.init_array` / `.fini_array` | its own fixed block in the PSRAM app area (Section 6.2) | process pool (SRAM) |
| main stack, second-thread stack, heap | process pool (SRAM) | process pool (SRAM) |
| big data | VRAM, as today | same |
| big read-only data | a data file in flash: direct pointer or VRAM view (Section 6.3) | same |

# 4. Code and data in two places

**Why the loader must put an app in two places:** the code of an app in
flash cannot be written while it runs, so its globals must be somewhere
writable. The loader therefore places the read-only sections (code,
constants, unwind table) in one area and the writable ones (globals) in
another, and links the two together.

## 4.1 SCL change (one patch)

`reloc::load_no_init()` takes **two arenas** instead of one: a section goes
to the code arena if it is not writable (`SHF_WRITE` clear: `.text`,
`.rodata`, `.ARM.exidx`, `.ARM.extab`), else to the data arena (`.data`,
`.bss`, `.init_array`, `.fini_array`). The sorted `.ARM.exidx` table goes
to the code arena. `module::used` becomes one value per arena. A single
arena stays possible (both the same), so the change is backward compatible.

Pointers between the two areas are plain absolute or PC-relative values:
ARM uses `R_ARM_ABS32` literals (`-mlong-calls`), RISC-V `auipc` pairs that
reach ±2 GB (`-mcmodel=medany`), so code in flash or PSRAM and data in SRAM
or PSRAM are no problem.

## 4.2 The PSRAM app area (512 KB)

- `0x11080000`–`0x110FFFFF`: the gap between the page tables and the swap
  tier, unused today (except `sdbench`'s scratch, which then borrows a free
  block of it). The swap tier keeps its 7 MB.
- Two uses, one first-fit allocator (32-byte granularity, under a mutex):
  - the **code of a loaded app** (not in flash yet, or not cacheable:
    Section 6.2), freed when it ends;
  - the **globals of each app in the flash cache**, a fixed block per app,
    kept as long as the app stays in the cache.
- Accessed through the **cached** alias only, so both cores see the same
  bytes; the swap DMA uses the uncached alias of other addresses.
- **The file is read into the top of the largest free block** (today: into
  the slot), so the file is no longer limited to 40,959 B.

## 4.3 Speed

Code in flash or PSRAM is fetched through the 16 KB XIP cache, which it
shares with the kernel's code (flash) and the page tables (PSRAM). A loop
that fits in the cache runs at full speed; code that does not waits for the
QSPI bus. The globals of an app in the flash cache are in PSRAM, behind the
same cache; its stack and heap are in SRAM. To be measured (Section 11):
MAT-ARM, CPPEH and the self-test, with code in SRAM, PSRAM and flash. An app
that needs SRAM speed can ask for it (`UNIX_CODE_IN_SRAM`, Section 5.2): it
is then loaded entirely into the pool, as today, and never cached.

# 5. Variable-size slots

## 5.1 The process pool

- `s_procs[4]` (191,616 B) splits into a **process table** (bookkeeping
  only: name, pid, threads, address space, input ring, C++ state; about
  0.6 KB per entry) and a **process pool**: one SRAM area of `POOL_KB`
  (CMake option; 184 KB on both roots to start with, the same SRAM as
  today).
- Each process takes **one contiguous block** from the pool at `exec`,
  sized from what it needs:

  ```text
  | (.data .bss .init/.fini_array: loaded apps only) | heap | main stack |
  ```

  An app in the flash cache has its globals in the PSRAM app area, so its
  pool block is only heap and stack.

  and, only if it calls `thread_create`, a second block for the second
  thread's stack (allocated then; `thread_create` returns `-1` if the pool
  has no room).
- First fit, 32-byte granularity, neighbours merge on free, under a mutex.
  `free` shows the pool's use and its largest free block (fragmentation).
- `kMaxProcs` rises from 4 to **8**: the 8 terminal channels and the 16
  address spaces already allow it; `RV_MAX_TASKS` rises to 8 (the task
  slots grow from 256 B to 512 B: the mailbox becomes 584 B of its 1 KB);
  `spawn` takes up to 8 names.

## 5.2 How an app says what it needs

libunix gets one macro; an app without it gets the defaults:

```c
#include "unix.h"
UNIX_APP_NEEDS (.stack = 8192, .heap = 32768, .thread_stack = 4096);
```

- It defines a small, read-only record `unix_needs_t` in a section of its
  own, `.unix_needs` (not placed: the loader reads it from the file, like
  the symbol table). Fields: a magic and version, `stack`, `heap`,
  `thread_stack`, and flags (`UNIX_CODE_IN_SRAM`).
- **Defaults** (Section 12): main stack 16 KB (what every app has today),
  heap 8 KB, second-thread stack 4 KB.
- The loader rounds each value up to 32 bytes and caps it (e.g. 64 KB for a
  stack, the pool's largest block for the heap). The heap's real end is
  passed to the app's allocator (`heap_lo` / `heap_hi`, as today).
- Large blocks still belong in VRAM: an app that wants megabytes calls
  `mmap` / `sys_vmalloc`, as MAT-ARM does.

## 5.3 What it gives

A typical app today uses well under its 44 KB: HELLO places 8 KB of code
and data and needs no heap. With its code in flash and the defaults, it
takes about 24 KB from the pool (16 KB stack, 8 KB heap), so the 184 KB pool holds the 8
processes the table allows, with room left; an app that needs 100 KB of
heap can have it, alone.

# 6. Flash

## 6.1 The flash-safe writer (`flash_op`)

One function in SRAM (`.sram_text`), used for every erase and program:

1. Take the loader lock and the swap lock (no DMA to PSRAM in flight, no
   page fault being served).
2. **Park Core 1** in an SRAM loop with its interrupts off:
   - Core 1 running µOS++ (native): an inter-core FIFO message makes it
     enter `park_in_sram()` and acknowledge;
   - Core 1 a guest (`rv_sup` / `arm_sup`, both in SRAM): the existing
     `sup_halt_req` / `sup_halted` handshake parks it; the guest's code in
     flash or PSRAM is not touched while it waits.
3. Disable interrupts on Core 0.
4. `xip_cache_clean_all`; read and keep the QMI registers of both chip
   selects (timing, read and write format and command).
5. ROM: `connect_internal_flash`, `flash_exit_xip`, the erase (one 4 KB
   sector) or the program (up to one 256 B page), `flash_flush_cache`.
6. Put flash back in its fast read mode and restore both chip selects'
   registers, as read in step 4 (Section 11).
7. Re-enable interrupts, release Core 1, release the locks.

A cache fill is many such steps, one sector erase or one page program
each, so the system runs (and the UART is read) between them.

## 6.2 The code cache

**`exec NAME`:**

1. Read the file (from FAT32) and compute its **key**: size, CRC32, ISA,
   and the **build id** (a hash of the OS's export table and of `arm_sup`'s:
   an app's imports point into them, so a kernel rebuild makes every cached
   copy stale).
2. **Hit** (an entry with that name and key): copy the initial `.data`
   from flash into the app's PSRAM globals block, zero `.bss`, take a pool
   block (stack, heap), and start the app at its entry in flash. No
   relocation.
3. **Miss:** choose a flash extent (Section 6.4) and a PSRAM globals block;
   link the app for those two addresses in a RAM buffer (a free block of
   the PSRAM app area); write the code, constants, unwind table and the
   initial `.data` to flash with `flash_op`; write the directory entry last;
   then run it as on a hit. A changed file has another key: its old entry
   is dropped and its extent reused.
4. **Not cached, loaded instead** (code into the PSRAM app area, globals in
   the pool):
   - when the same app is already running from the cache (its globals block
     is single: one instance at a time from flash);
   - when the store has no room even after dropping old entries that are
     not running;
   - when the app asks for SRAM (`UNIX_CODE_IN_SRAM`).

**Cost of a miss:** for 20 KB of code, about 5 sector erases and 80 page
programs: about 0.3 s more on that one `exec` (typical times; the chip's
real ones in Section 11). The shell prints one line (`caching NAME in
flash`), and the host scripts must not type meanwhile (Section 2.1).

**Shell:** `flash` lists the cache and the data files (name, size, key,
stale or not, free space); `flash rm NAME`; `flash clear`.

## 6.3 Large read-only data in flash

- An app's constants (`.rodata`) are in flash with its code: they cost
  neither SRAM nor PSRAM.
- **Data files:** `flash put FILE.DAT` copies a FAT32 file into the app store
  unchanged (4 KB aligned; an explicit, rare write). An app then has two
  ways to use it, through new calls appended to the `sys` table (the table
  only grows, old apps are unaffected):

  ```c
  const void* sys_flash_map (const char* name, uint32_t* size);  /* XIP pointer */
  void*       sys_flash_mmap (const char* name, uint32_t* size); /* VRAM view   */
  ```

  - `sys_flash_map`: the file's address in the cached flash window; read at
    XIP speed, no copy, nothing else involved. The fastest way.
  - `sys_flash_mmap`: maps the file into the app's own VRAM with
    `tlb_mmap_in (space, ..., TLB_PROT_READ, TLB_MAP_PRIVATE |
    TLB_MAP_DIRECT, flash pointer)`, which `libtlb_smmu` already supports:
    a page is copied from flash into an SRAM frame on its first access, and
    dropped when evicted (it is clean, so nothing goes to PSRAM or the
    microSD). With `TLB_PROT_RW` the app gets a private, writable copy
    (copy-on-write: a written page then goes to swap like any other). Each
    access traps like any VRAM access; the point is a VRAM address, private
    writes, and freeing the mapping with `munmap`, all with no swap space.

## 6.4 The app store

- 12 MB at `0x10400000`–`0x10FFFFFF` (CMake option `APP_STORE_MB`; the
  start leaves the kernel room to grow and is erased by nobody else).
- **One store for all apps:** every cached app and every data file has its
  own **extent** in it, a run of 4 KB sectors (4 KB is the erase unit).
  Today's apps place 1 to 11 KB, so most take 1 to 3 sectors, and 12 MB
  holds far more apps than the directory lists. Several apps run from
  flash at the same time, each from its own extent, with its own globals
  block (PSRAM) and its own stack and heap (pool); the one-instance limit
  is per app.

  ```text
   0x10400000  directory, copy A (16 KB) | copy B (16 KB): 256 entries
   0x10408000  HELLO      code + constants + initial .data   4 KB
               CPPEH      ...                                 8 KB
               MAT-RV     ...                                12 KB
               TABLE.DAT  data file                         200 KB
               ... free ...
   0x10FFFFFF
  ```
- **Directory:** **256 entries** of 64 bytes, 16 KB (4 sectors), in two
  copies used alternately (32 KB): entries {magic, kind (code / data file), name, key (size, CRC32, ISA,
  build id), flash offset and size, initial-`.data` offset and size, `.bss`
  size, PSRAM globals address, entry, init / fini ranges, exidx, the
  `unix_needs_t`, CRC}.
- **The entry is written last**, with its CRC, so a power cut during a fill
  leaves no half entry: an entry without a valid CRC is ignored and its
  extent is free space.
- **Dropping an entry** programs its state word to zero (flash bits go from
  1 to 0 without an erase). When the directory copy in use is full (256
  entries written since it was erased), the live entries are copied to the
  other copy, and the old one is erased: 4 sector erases per 256 fills.
- Extents are 4 KB aligned, first fit. When there is no room, entries of
  apps that are not running are dropped, oldest first. A sector is erased
  only when it is reused (flash endures about 100,000 erases per sector).
- The PSRAM globals blocks are given out again at boot from the directory
  (the directory records each block's address).

# 7. Guests

- Native or guest is still chosen by `e_machine`. A guest's code may be in
  the PSRAM app area or in flash: `code_addr` in its task slot is just an
  address, and Core 1 fetches through the same XIP cache.
- `arm_sup` and `rv_sup` stay in SRAM: they must keep running while
  `flash_op` parks Core 1.
- The guest's stack and heap come from the pool, as for native apps.

# 8. What changes where

| Part | Change |
|---|---|
| SCL (patch 0004) | two arenas in `load_no_init`; `module::used` per arena |
| `main.cpp` | process table + pool; the PSRAM app area; `exec` with the code cache; `flash`, `flash put`, `flash rm`, `flash clear`; `sys_flash_map`, `sys_flash_mmap`; `free` shows pool, app area, store |
| new `flash_op.c` (SRAM) | the flash-safe writer, Core 1 parking, the JEDEC id |
| new `app_store.cpp` | the directory, extents, keys, build id |
| `rp2350_uos_smp.cpp` | app area constants; `sdbench` scratch from the app area |
| libunix | `UNIX_APP_NEEDS`, `unix_needs_t`; `sys_flash_map`, `sys_flash_mmap` |
| `unix_abi.h` | the two calls appended; `unix_needs_t` |
| `guest_bridge.h`, `rv_bridge.h` | `RV_MAX_TASKS` 8 |
| `rv_sup`, `arm_sup` | park on `sup_halt_req` (for `flash_op`) |
| `os_config.json` | done: every size is a key there (`sram_pool_kb`, `default_heap_kb`, `app_store_mb`, `app_area_kb`, ...), `gen/os_config.h` at configure time; `app_image_kb` goes at step 2 |
| tests | self-test: a big app (file > 40 KB, code > 24 KB), 8 processes, a cache miss then a hit (and after a changed file), a stale entry, `sys_flash_map` / `sys_flash_mmap`; the mixt scripts |

# 9. Steps

1. **SCL two arenas** and the PSRAM app area: loaded apps' code in PSRAM,
   globals and stacks still in a fixed-size pool block. Measure speed.
2. **Variable-size slots:** the pool allocator, `UNIX_APP_NEEDS`,
   `kMaxProcs` 8, second-thread stack on demand.
3. **`flash_op`** alone, tested on a scratch sector of the store: erase,
   program, read back; PSRAM data intact, both cores and the swap still
   working; the JEDEC id printed.
4. **The code cache** and its directory.
5. **Data files:** `flash put`, `sys_flash_map`, `sys_flash_mmap`.

Each step is built for both roots, tested in QEMU where possible, then on
the board, and committed on its own.

**Step 1, as implemented** (QEMU tested; board: `--all` 89 pass / 0 fail on both roots):

- SCL patch `0004`: `reloc::load_split_no_init (image, code, data,
  resolve)`; each `reloc::area` has a buffer and a run address.
- `main.cpp`: the PSRAM app area (`kAppAreaBase` `0x11080000`, 512 KB; a
  table of up to 16 used blocks, first fit); `exec` reads the file into the
  top of the largest free gap, places the code at its bottom (the gap then
  shrinks to the code) and the globals in the slot's image area, whose rest
  stays the heap (24 KB, as before). Without PSRAM, `exec` loads as before.
  `proc_slot_t::code_base` / `code_blk`; the block is freed and the unwind
  table unregistered when the slot is reaped. `sdbench` borrows a 64 KB
  block (its old fixed scratch was inside the area); `free` shows the area.
- QEMU (Cortex-M33, the loader block of `main.cpp` unchanged, a RAM
  stand-in for the area): CPPEH, CPPDEMO, OPER twice each next to another
  block: 0 failed checks, code 2.9 to 3.6 KB in the area, globals 4 to 56 B
  in the slot, heap fully free after, every block freed. The split itself,
  also with the code linked for another address than its buffer (the flash
  case): ARM (CPPEH, CPPDEMO, OPER) and RISC-V (OPER-RV, TPC-RV, MAT-RV).

# 10. Limits that remain

- An app runs from flash one instance at a time; a second instance is
  loaded into PSRAM.
- The first `exec` of a new or changed app is slower (the flash write);
  after a kernel rebuild every cached app is written again once.
- Writing flash freezes the board for up to about 45 ms per sector (more for
  a slow erase); typed input during a cache fill can be lost.
- Code in flash or PSRAM is slower than in SRAM when it does not fit in the
  16 KB cache, which it shares with the kernel.
- The SRAM pool still bounds the sum of all stacks and heaps (184 KB).
- Code can never run from VRAM.

# 11. What the OS finds out by itself (no probe needed)

The system never depends on a debug probe: OpenOCD only flashes the kernel
image. Everything `flash_op` needs, the OS reads on the board itself:

1. **The QMI settings** (timing, read and write format and command, for
   both chip selects): `flash_op` reads them right before each write, keeps
   them in RAM, and writes them back after (pico-sdk does the same for chip
   select 1). If the boot left flash in continuous-read mode (mode bits, no
   command byte), restoring the registers is not enough: the OS then sends
   one quad read with the mode bits, in direct mode, so the chip is back in
   that mode before XIP resumes.
2. **The flash chip's JEDEC id** (command `0x9F`, sent by the same SRAM
   routine): printed at boot and by `uname`, so its real erase and program
   times can be looked up in its datasheet.
3. **The mailbox** (computed): `rv_bridge_t` is 328 B with 4 task slots;
   8 slots make it 584 B, within the 1 KB at `0x2007F000`.
4. **Speed:** MAT-ARM's time and the boot self-test time with code in
   SRAM, PSRAM (after step 1) and flash (after step 4).

# 12. Decided, and still open

| Question | |
|---|---|
| How code gets into flash | **decided:** automatic code cache at `exec` |
| Flash in the VRAM machinery | **decided:** read-only (copy-on-write) VRAM views of data files in flash |
| PSRAM | **decided:** swap tier kept at 7 MB; only the free 512 KB gap is used |
| App store location and size | proposed: `0x10400000`, 12 MB, shared by all apps |
| Directory | **decided:** 256 entries (apps and data files) |
| Default needs of an app | proposed: main stack 16 KB, heap 8 KB, second-thread stack 4 KB |
| Pool size | proposed: 184 KB on both roots (as today); more on the ARM root (67 KB free)? |
| Max processes | proposed: 8 |


# Before step 2: libraries in flash, the µOS++ API, newlib (agreed design, not implemented)

Replaces the earlier mutex/semaphore proposal: apps get the whole µOS++
API instead.

## Ground rules (agreed)

- The OS: code in flash (XIP), data in SRAM; it does not use VRAM.
- Apps and libraries: code and constants in flash, each at its own flash
  address (no MMU: code cannot run from VRAM). Same addresses are shared
  only by VRAM data (per ASID).
- Direct memory (SRAM, PSRAM at its cached address) holds `.data`, `.bss`,
  stacks and the heap. VRAM (trapped, about 2 µs an access) only for what
  an app asks for explicitly (`mmap`, `sys_vmalloc`, `.vram_bss`): data
  bigger than its direct memory, or used rarely or in bulk (`sys_vread` /
  `sys_vwrite`); a guide: above about 32 KB a buffer.
- ARM first; RISC-V later (the design works for both).

## Libraries: built `-r`, linked per slot

- **Build:** like an app, `gcc -r` (`ET_REL`), `-mlong-calls`, no
  `-fPIC`. A library is a `.LIB` file (8.3 name) with its exports
  (global symbols) and its imports (kernel, other libraries).
- **Why not `-fPIC`:** checked with GCC 15: ARM
  `-msingle-pic-base -mpic-register=r9` reaches data through `r9`, but
  calls and function pointers between libraries then need `r9` switched
  by veneers (fragile with stack arguments and callbacks); RISC-V GCC has
  no such option; `-mid-shared-library` does not exist for ARM.
- **Per-process data (v2):** each process slot has a fixed **library data
  window** of 64 KB in PSRAM (cached, direct). A library is linked once per
  slot it is used in: code run address = its flash copy, data run address
  = in that slot's window (SCL patch 0004: code and data in two areas,
  each with its own run address). Each process thus has its own library
  data; constants stay in flash; function pointers and calls between
  libraries are plain addresses; no `r9`, no veneers; apps stay `-r`.
- **Flash copies:** the slot-k copy of a library is written to the store
  the first time the library is used in slot k (the flash code cache,
  key: name + build id + ISA + slot); later uses only look it up. At most
  `max_procs` copies of a library; the 12 MB store holds plenty.
- **Libraries that use libraries:** linked for the same slot, so their
  addresses are fixed too; the loader orders them by their imports and
  refuses a cycle.

## Deploying, loading, unloading

- **Deploy (like now):** `shell.sh` puts the `.LIB` files on the SD card
  (`--app`-style option); the OS writes the flash copies on first use
  (`flash_op`, step 3). No probe at run time.
- **At `exec`:** the app's imports are resolved in this order: the kernel
  export table, the libraries already in this slot, then libraries on the
  card (linked for the slot, written to flash on first use, with their own
  imports, recursively). Then for each library, in import order: copy its
  `.data` into the slot's window, zero its `.bss`, run its constructors.
  Then the app.
- **At reap / `kill`:** the app's destructors, then each library's in
  reverse order; the window is free again. Flash copies stay until
  `lib rm NAME` (drops every slot copy of it).
- **Library table:** in the store directory (flash): one entry per slot
  copy (name, build id, ISA, slot, flash extent, data size, export table).
  At run time, per slot in SRAM: the libraries loaded and their window
  offsets. `lib ls` shows both.

## The µOS++ API for apps (native apps)

- **Export table:** generated at build time from the kernel ELF: every
  global function and object of µOS++ (C and C++ names), so an app
  resolves any of them by name. Apps are tied to the kernel build: the
  build id is checked at `exec`.
- **Guests (the other ISA on Core 1):** no µOS++ (it runs on Core 0, in
  the root's ISA).
- **Object tracking (`kill` drops objects):** the OS records each µOS++
  object an app creates (thread, mutex, semaphore, queue, timer, ...) in
  its slot; at the end or at `kill` it stops the app's threads, then
  destroys its objects, before the slot memory is freed. (How: wrap the
  constructors/creators the export table hands out, or a hook in µOS++:
  to analyse.)

## newlib

- Per process (stdout, `errno`, the `malloc` arena are per process).
  With per-slot libraries, newlib-nano can be a library (`LIBC.LIB`):
  one flash copy per slot, its data in the slot's window. libunix gives
  its system calls: `_write` (the app's tty), `_read`, `_sbrk` (the app's
  heap), `_open` / `_close` / `_lseek` (FAT32).

## Recording µOS++ objects per app: wrappers (chosen)

| | Wrappers in the export table | Hook inside µOS++ |
|---|---|---|
| How | the export table hands an app a small OS function for each creator / constructor and destructor (thread, mutex, semaphore, queue, timer, event flags, pool); it records the object in the slot, then calls µOS++ | a fourth µOS++ patch: a callback in every object constructor and destructor |
| Speed | a few instructions more at create and destroy only (rare); lock, wait, post run straight into µOS++, unchanged | the same |
| Memory | a table per slot, about 8 B an object (32 objects: 256 B a slot, 2 KB for 8 slots) | the same table; the hook code in the kernel |
| Catches | everything the app creates through exported names, C and C++ (µOS++ constructors are out-of-line functions, so they go through the table) | also objects the kernel creates for itself: must then filter them out |
| Cost to keep | OS code only | a patch on every µOS++ update |

Both cost the same at run time; wrappers need no kernel patch and record
only what apps create, so they are chosen. At the end or at `kill`: stop
the app's threads, destroy its recorded objects in reverse order, then
free the slot.

## Memory map: general configuration and use

Today's addresses (`--all` builds); *planned* marks what this design adds.

### SRAM (512 KB at `0x20000000`): the OS's data, the process slots

```text
 ARM root                                   RISC-V root
 0x20000000 +--------------------------+    0x20000000 +--------------------------+
            | .data/.bss of the OS     |               | .data/.bss of the OS     |
 0x20006000 | s_frames: TLB page       |    0x2000A380 | s_procs: 4 slots,        |
            |   frames 128 KB          |               |   187 KB (24 KB image +  |
 0x20026000 | s_procs: 4 slots, 187 KB |               |   16 KB + 4 KB stacks    |
            |   (24 KB image: globals  |               |   each)                  |
            |   + heap; 16 KB + 4 KB   |    0x2003A000 | s_frames: 128 KB         |
            |   stacks, each)          |               | rest of .bss             |
            | rest of .bss             |    0x2006EF70 | µOS++ heap (45 KB),      |
 0x20067848 | µOS++ heap 16 KB         |               |   the rest of RAM        |
 0x2006B848 | boot stack 8 KB          |    0x2007A000 +--------------------------+
 0x2006D848 | free (67 KB)             |               | arm_sup (Core 1, ARM     |
 0x2007E000 +--------------------------+               |   guests, C++ runtime)   |
            | rv_sup (Core 1) 4 KB     |    0x2007F000 | mailbox 1 KB, its stack  |
 0x2007F000 | mailbox 1 KB, its stack  |    0x20080000 +--------------------------+
 0x20080000 +--------------------------+
```

The OS's code runs from flash; only `libtlb_smmu`'s hot code is in SRAM.
Step 2 replaces the 4 fixed slots by one pool (`sram_pool_kb`).

### PSRAM (8 MB; `0x11000000` cached, `0x15000000` uncached)

```text
 offset   today                              planned (option A)
 0 KB     +------------------------------+   +------------------------------+
          | L2 page tables 512 KB        |   | L2 page tables 512 KB        |
 512 KB   +------------------------------+   +------------------------------+
          | app area 512 KB: app code,   |   | app area 512 KB              |
          |   one block per app (cached) |   |                              |
 1 MB     +------------------------------+   +------------------------------+
          | swap tier 7 MB (uncached,    |   | library data windows:        |
          |   DMA): VRAM pages evicted   |   |   64 KB x max_procs (cached) |
          |   from SRAM, before SD       |   | 512 KB with 8 (to 1.5 MB)    |
          |                              |   +------------------------------+
          |                              |   | swap tier 6.5 MB (uncached)  |
 8 MB     +------------------------------+   +------------------------------+
```

The swap base and size are `libtlb_smmu` port constants
(`kPsramSwapOff`, `kPsramSwapBytes` in `rp2350_uos_smp*.cpp`): option A
moves them to 1.5 MB / 6.5 MB and puts the window base and size in
`os_config.json`.

### Flash (16 MB at `0x10000000`, XIP through the 16 KB cache)

```text
 0x10000000 +-------------------------------------------+
            | kernel image (OpenOCD): 462 KB ARM,       |
            |   480 KB RISC-V, with --all               |
            | free, room for the kernel to grow         |
 0x10400000 +-------------------------------------------+
            | app store 12 MB (planned, steps 4-5):     |
            |   directory 2 x 16 KB (256 entries)       |
            |   extents of 4 KB sectors:                |
            |   - app code cache (one copy per app)     |
            |   - library copies (one per slot used)    |
            |   - data files (flash put)                |
 0x11000000 +-------------------------------------------+
```

### VRAM (256 MB window at `0x60000000`, trapped, per ASID)

```text
 0x60000000 +-------------------------------------------+
            | private to each process (its ASID):       |
            |   mmap, sys_vmalloc, .vram_bss            |
            |   (the self-test's 16 MB .vram_bss too)   |
            |   flash data files mapped read-only or    |
            |   copy-on-write (planned, sys_flash_mmap) |
 0x6FF00000 +-------------------------------------------+
            | shared memory 1 MB (shm_open), all apps   |
 0x6FFFFFFF +-------------------------------------------+
```

Backed by the SRAM frames, then the PSRAM swap tier, then the SD card.
Code never runs from VRAM.

## Open points

- `os_config.json`: `lib_window_kb` (64), the window base; the swap tier
  constants follow (option A, agreed: swap 7 MB becomes 6.5 MB).
- Order: libraries (and the µOS++ API, newlib) before step 2; step 2 must
  keep a fixed window per slot index.
