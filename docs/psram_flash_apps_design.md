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

This design lifts those limits with three changes:

1. **Code in PSRAM:** at `exec`, an app's code and constants go into a
   1.5 MB code area in PSRAM; only what must be fast and private stays in
   SRAM.
2. **Flash:** (a) an app can be **installed** into flash once and then runs
   from there, with no loading, across reboots; (b) **large read-only
   data** (an installed app's constants, and data files) is read straight
   from flash.
3. **Variable-size slots:** each process takes from one SRAM pool only what
   it needs (stack, heap, data), instead of a fixed 44 KB; more processes
   can run.

Nothing here is implemented yet. Section 11 lists what the OS finds out by itself
(no probe needed), and Section 12 the questions to decide.

# 2. Facts this design rests on (checked in the code)

| Fact | Where |
|---|---|
| Both roots run the kernel from flash (XIP): `main` and `proc_spawn` are at `0x1000xxxx`; only `libtlb_smmu` is copied to SRAM. (Some docs say the ARM root runs from SRAM: only true of the MMU code.) | `unix.ld`, `unix_rv.ld`; `nm` of both builds |
| The kernel image takes about 460 KB of flash (`0x10000000`–`0x10073000`, all 27 apps built in). OpenOCD's `program` erases only the sectors it writes, so flash above the image survives a reflash. | `objdump -h`; `shell.sh` (`program $ELF verify`) |
| PSRAM (8 MB, QMI chip select 1) is mapped at `0x11000000` (cached) and `0x15000000` (uncached). Used today: 0–512 KB the L2 page tables (cached alias), 1–8 MB the 7 MB swap tier (uncached alias, DMA). 512 KB–1 MB is free, except `sdbench`'s scratch at `0x150E0000`. | `tlb_smmu/src/ports/rp2350_uos_smp.cpp` |
| Apps run privileged (ARM: MPU with `PRIVDEFENA`; RISC-V: M-mode, PMP entry 1 is RWX for all memory). Code may run from PSRAM or flash without protection changes. | `tlb_mpu.c`, `tlb_pmp_rv.c` |
| VRAM (`0x60000000`) is emulated: every load / store traps (about 2 µs). It can hold data but never code. | `tlb_emulate.c`, `tlb_emulate_rv.c` |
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

**Consequence:** flash is written rarely and on purpose (install,
uninstall), never on a normal `exec`, and in small steps with the system
running in between.

# 3. The new memory picture

```text
 SRAM (520 KB)        kernel .data/.bss, µOS++ heap, stacks
                      + the PROCESS POOL (variable-size slots)   <- stacks, heaps, small data
                      + guest supervisor, mailbox (top)

 PSRAM (8 MB)   0x11000000  L2 page tables            512 KB   (as today)
                0x11080000  APP CODE AREA             1.5 MB   (new: code, constants, unwind tables)
                0x11200000  swap tier                 6 MB     (was 7 MB)

 Flash (16 MB)  0x10000000  kernel image              ~0.5 MB  (OpenOCD)
                0x10400000  APP STORE                 12 MB    (new: installed apps, data files)
                            (4 MB boundary: room for the kernel to grow)

 VRAM (256 MB)  0x60000000  per-process virtual memory: big data (as today)
```

Where each part of an app goes:

| Part | `exec` of a file (loaded) | installed app (flash) |
|---|---|---|
| code (`.text`), constants (`.rodata`), `.ARM.exidx` | PSRAM code area | flash, in place |
| `.data`, `.bss`, `.init_array` / `.fini_array` | process pool (SRAM) | a fixed PSRAM area of its own (Section 6.2) |
| main stack, second-thread stack | process pool (SRAM) | process pool (SRAM) |
| heap (`new`, `malloc`) | process pool (SRAM) | process pool (SRAM) |
| big data | VRAM (`mmap`, `sys_vmalloc`), as today | same |

# 4. Code in PSRAM (change 1)

## 4.1 The code area

- 1.5 MB at `0x11080000`–`0x111FFFFF`: the free 512 KB plus 1 MB taken from
  the swap tier, which becomes 6 MB at `0x11200000` (the microSD tier is
  unchanged). `sdbench` borrows a free block of the code area instead of
  its fixed scratch address.
- Accessed through the **cached** alias only: the loader writes the code
  there, and both cores fetch it through the same cache, so they see the
  same bytes. The swap DMA uses the uncached alias of other addresses, so
  it never meets code lines.
- A first-fit allocator with 32-byte granularity, under a mutex; blocks are
  freed when the process is reaped.

## 4.2 Loading

1. **Read the file** into the top of the largest free block of the code
   area (today: into the slot). The 40,959-byte file limit becomes the size
   of that block, so in practice the size of the code area.
2. **Size it:** add up the sections per destination: code area (executable
   or read-only sections, the sorted `.ARM.exidx`), pool (writable
   sections). This is `elf_placed_bytes`, split in two.
3. **Allocate** the code block (from the bottom of the same free block, the
   file being at its top) and the pool block (Section 5).
4. **Load:** SCL places each section into its area, resolves the imports,
   applies the relocations. Pointers from code to data and back are plain
   absolute or PC-relative values: ARM uses `R_ARM_ABS32` literals
   (`-mlong-calls`), RISC-V `auipc` pairs that reach ±2 GB
   (`-mcmodel=medany`), so a code area in PSRAM and data in SRAM are no
   problem.
5. The file's bytes are then dead and their space is free again.

## 4.3 SCL change (one patch)

`reloc::load_no_init()` takes **two arenas** instead of one: a section goes
to the code arena if it is not writable (`SHF_WRITE` clear: `.text`,
`.rodata`, `.ARM.exidx`, `.ARM.extab`), else to the data arena (`.data`,
`.bss`, `.init_array`, `.fini_array`). The sorted `.ARM.exidx` table goes
to the code arena. `module::used` becomes one value per arena. A single
arena stays possible (both the same), so the change is backward compatible.

## 4.4 Speed

Code in PSRAM is fetched through the 16 KB XIP cache, which it shares with
the kernel's code (flash) and the page tables (PSRAM). A tight loop that
fits in the cache runs at full speed; code that does not fit waits for the
QSPI bus (125 MHz PSRAM). To be measured (Section 11): MAT-ARM, CPPEH and
the self-test with code in SRAM and in PSRAM. If a small, hot app suffers,
it can ask for its code in SRAM (`UNIX_CODE_IN_SRAM`, Section 5.2); the
loader then uses the pool for everything, as today.

# 5. Variable-size slots (change 3)

## 5.1 The process pool

- `s_procs[4]` (191,616 B) splits into a **process table** (bookkeeping
  only: name, pid, threads, address space, input ring, C++ state; about
  0.6 KB per entry) and a **process pool**: one SRAM area of `POOL_KB`
  (CMake option; 184 KB on both roots to start with, the same SRAM as
  today).
- Each process takes **one contiguous block** from the pool at `exec`,
  sized from what it needs:

  ```text
  | .data .bss .init/.fini_array | heap | main stack |
  ```

  and, only if it calls `thread_create`, a second block for the second
  thread's stack (allocated then; `thread_create` returns `-1` if the pool
  has no room).
- First fit, 32-byte granularity, neighbours merge on free, under a mutex.
  `free` shows the pool's use and its largest free block (fragmentation).
- `kMaxProcs` rises from 4 to **8**: the 8 terminal channels and the 16
  address spaces already allow it; `RV_MAX_TASKS` rises to 8 (the task
  slots grow from 256 B to 512 B in the 1 KB mailbox, to be checked);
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
and data and needs no heap. With code in PSRAM and the defaults, it takes
about 16 KB + its data from the pool, so the 184 KB pool holds the 8
processes the table allows, with room left; an app that needs 100 KB of
heap can have it, alone.

# 6. Flash (change 2)

## 6.1 The flash-safe writer (`flash_op`)

One function in SRAM (`.sram_text`), used for every erase and program:

1. Take the loader lock and the swap lock (no DMA to PSRAM in flight, no
   page fault being served).
2. **Park Core 1** in an SRAM loop with its interrupts off:
   - Core 1 running µOS++ (native): an inter-core FIFO message makes it
     enter `park_in_sram()` and acknowledge;
   - Core 1 a guest (`rv_sup` / `arm_sup`, both in SRAM): the existing
     `sup_halt_req` / `sup_halted` handshake parks it; the guest's code in
     PSRAM is not touched while it waits.
3. Disable interrupts on Core 0.
4. `xip_cache_clean_all`; save the QMI registers of both chip selects
   (timing, read and write format and command).
5. ROM: `connect_internal_flash`, `flash_exit_xip`, the erase (one 4 KB
   sector) or the program (up to one 256 B page), `flash_flush_cache`.
6. Put flash back in its fast read mode and restore both chip selects'
   registers, as read in step 4 (Section 11).
7. Re-enable interrupts, release Core 1, release the locks.

An install is many such steps: one sector erase or one page program each,
so the system runs (and the UART is read) between them. The shell shows a
progress line, and the host scripts must not type during an install.

## 6.2 Installed apps

**`install NAME.ELF`** (shell command):

1. Load the file as for `exec`, but with the code arena at the app's
   **flash** address (chosen in the app store) and the data arena at a
   **fixed PSRAM address** reserved for this installed app, in a RAM
   buffer (the code area's free block).
2. Program the relocated code (and constants and unwind table) into flash
   with `flash_op`, then the directory entry (Section 6.4), last.

**Why the data of an installed app has a fixed address, in PSRAM:** the
code in flash contains the data's addresses (ARM literals, RISC-V `auipc`
pairs) and cannot be patched at each `exec`. So the data must be at the
same address every time. A fixed PSRAM area per installed app does that
without holding SRAM; it is copied fresh from the stored initial `.data`
image (and `.bss` zeroed) at each `exec`. The heap and the stacks hold no
addresses in the code, so they stay in the pool, in SRAM. The PSRAM for
these data areas comes from the code area (reserved at install, kept until
uninstall).

**Limit:** an installed app runs **one instance at a time** (its data area
is single). A second `exec` of the same name falls back to loading the
file from FAT32 into the code area, if it is there.

**`exec NAME`**: if `NAME` is installed and its entry valid, the OS copies
`.data`, zeroes `.bss`, allocates the pool block (stack, heap), and starts
the app at its flash entry: no file read, no relocation. Else it loads the
file, as in Section 4.

**`uninstall NAME`**, **`ls -i`** (list installed apps, sizes, free space).

**Validity:** an installed native ARM app has the OS's runtime addresses
(`new`, `__cxa_throw`, ...) written into it; an ARM guest on the RISC-V
root has `arm_sup`'s. After a kernel rebuild these change. So each entry
records a **build id** (a hash of the export table's addresses and of
`arm_sup`'s table); an entry with another build id is ignored, and the app
is loaded from FAT32 instead (and `ls -i` shows it as stale; `install`
again to refresh it).

## 6.3 Large read-only data in flash

- An installed app's `.rodata` (tables, strings, fonts) is in flash with
  its code: it costs neither SRAM nor PSRAM.
- **Data files:** `install FILE.DAT` stores a FAT32 file in the app store
  unchanged (4 KB aligned). A new call, appended to the `sys` table (the
  table only grows, old apps are unaffected):

  ```c
  const void* sys_flash_map (const char* name, uint32_t* size);
  ```

  returns its address in the cached flash window (or null): the app reads
  it like a `const` array, at XIP speed, with no copy. For long sequential
  reads the uncached alias (`0x14000000` + offset) avoids evicting code
  from the cache; the call can return that with a flag.

## 6.4 The app store

- 12 MB at `0x10400000`–`0x10FFFFFF` (CMake option `APP_STORE_MB`; the
  start leaves the kernel room to grow and is erased by nobody else).
- **Directory:** the first two 4 KB sectors, used alternately: 64-byte
  entries {magic, kind (app / data), name, ISA, build id, flash offset and
  size, initial-`.data` offset and size, `.bss` size, PSRAM data address,
  entry, init / fini ranges, exidx, the `unix_needs_t`, CRC}.
- **Writing an entry last**, with its CRC, makes an install safe against a
  power cut: an entry without a valid CRC is ignored and its extent is free
  space.
- **Uninstall** programs the entry's state word to zero (flash bits go from
  1 to 0 without an erase). When the directory sector is full, the live
  entries are copied to the other sector, which is then erased: one sector
  erase per 64 installs.
- Extents are 4 KB aligned, first fit; erased only when reused, so a sector
  is erased once per install that reuses it (flash endures about 100,000
  erases per sector).

# 7. Guests

- Native or guest is still chosen by `e_machine`. A guest's code may be in
  the PSRAM code area or in flash: `code_addr` in its task slot is just an
  address, and Core 1 fetches through the same XIP cache.
- `arm_sup` and `rv_sup` stay in SRAM: they must keep running while
  `flash_op` parks Core 1.
- The guest's stack and heap come from the pool, as for native apps.

# 8. What changes where

| Part | Change |
|---|---|
| SCL (patch 0004) | two arenas in `load_no_init`; `module::used` per arena |
| `main.cpp` | process table + pool; the code-area allocator; `exec` split placement; `install` / `uninstall` / `ls -i`; `sys_flash_map`; `free` shows pool, code area, store |
| new `flash_op.c` (SRAM) | the flash-safe writer, Core 1 parking |
| `rp2350_uos_smp.cpp` | swap tier 6 MB at `0x11200000`; code area constants; `sdbench` scratch |
| libunix | `UNIX_APP_NEEDS`, `unix_needs_t`; `sys_flash_map` |
| `unix_abi.h` | `sys_flash_map` appended; `unix_needs_t` |
| `guest_bridge.h`, `rv_bridge.h` | `RV_MAX_TASKS` 8 |
| `rv_sup`, `arm_sup` | park on `sup_halt_req` without returning to Core 0's control (for `flash_op`) |
| CMake | `POOL_KB`, `APP_STORE_MB`, `CODE_AREA_KB`; `APP_IMAGE_KB` goes |
| tests | self-test: a big app (file > 40 KB, code > 24 KB), 8 processes, `install` / `exec` / `uninstall`, `sys_flash_map`; the mixt scripts |

# 9. Steps

1. **SCL two arenas** and the PSRAM code area; fixed-size pool blocks
   first (stack 16 KB + 8 KB data/heap), so only the code moves. Measure
   speed (Section 11).
2. **Variable-size slots:** the pool allocator, `UNIX_APP_NEEDS`,
   `kMaxProcs` 8, second-thread stack on demand.
3. **`flash_op`** alone, tested with a scratch sector (erase, program,
   read back, PSRAM data intact, both cores and the swap still working).
4. **Installed apps** and the directory.
5. **Data files** and `sys_flash_map`.

Each step is built for both roots, tested in QEMU where possible, then on
the board, and committed on its own.

# 10. Limits that remain

- An installed app: one instance at a time; reinstall after a kernel
  rebuild.
- Writing flash freezes the board for up to about 45 ms per sector (more
  for a slow erase); typed input during an install can be lost.
- Code in PSRAM or flash is slower than in SRAM when it does not fit in the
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
4. **Speed of code in PSRAM:** measured after step 1, MAT-ARM's time with
   code in SRAM and in PSRAM, and the boot self-test time.

# 12. Questions to decide

| Question | Proposal |
|---|---|
| Code area size | 1.5 MB (`0x11080000`), swap 7 → 6 MB |
| App store location and size | `0x10400000`, 12 MB |
| Default needs of an app | main stack 16 KB, heap 8 KB, second-thread stack 4 KB |
| `.data` / `.bss` of a loaded app | in the SRAM pool (fast); an app may ask for PSRAM instead? |
| Pool size | 184 KB on both roots (as today); more on the ARM root (67 KB free)? |
| Max processes | 8 |
| `exec` of an installed but stale app | load from FAT32 silently, with a warning line |
| Auto-install | none: `install` is explicit |
