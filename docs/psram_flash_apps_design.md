---
title: "Bigger and more apps: code in PSRAM and flash, variable-size slots (design)"
subtitle: "Flash writer, streamed cache, data files and app-store layout (PSRAM dyn)"
date: "22 December 2026"
---

# 1. Goal

Before this design, an app lived entirely in a fixed SRAM slot: a 24 KB
image area (code, data, `.bss`, heap), a 16 KB main stack and a 4 KB
second-thread stack, 4 slots, 186 KB of SRAM. So an app's code was at most
about 20 KB, its file at most 40,959 B, and at most 4 apps ran, although
the board has 16 MB of flash, 8 MB of PSRAM and a 256 MB virtual window.
Steps 1 and 2 (Section 9) have removed those limits.

The choices (decided):

1. **Flash holds the apps' code, as an automatic cache.** The first `exec`
   of an app (or of a changed file) links its code for a flash address and
   writes it there; every later `exec` runs it straight from flash, with no
   loading, across reboots. Flash is written only when an app is new or
   changed: a rare event.
2. **PSRAM stays the swap tier** (with `code_arena_kb = 0` (arena off): 6.5 MiB nominal since the libraries, option A: 1–1.5 MB holds their data windows, 1,656 usable slots after the top bitmap; 5.5 MiB nominal on the ARM root since the apps' heap area, Section 9, 1,400 usable slots; a nonzero `code_arena_kb` inserts an executable arena, reserved 4 KB PSRAM staging slot and 16-byte-per-page metadata before swap and reduces it; active page-in staging is a 4 KB SRAM buffer). Only the free 512 KB
   below it is used: a small code area for an app while it is not (yet) in
   flash, and the globals of the apps whose code is in flash.
3. **Flash in the VRAM machinery:** a data file kept in flash can be mapped
   into an app's virtual memory, read-only; a page is filled from flash when
   first touched, and simply dropped when evicted (no swap write).
4. **Variable-size slots:** each process takes from one SRAM pool only what
   it needs (stack, heap), instead of a fixed 44 KB; more processes run.

**Status:** steps 1–5 described here were subsequently implemented; §9
carries the as-implemented notes, while the earlier sections keep the
original design rationale. Section 11 lists what the OS finds out by
itself (no probe needed), and Section 12 the questions that were open.

# 2. Facts this design rests on (checked in the code)

| Fact | Where |
|---|---|
| Both roots run the kernel from flash (XIP): `main` and `proc_spawn` are at `0x1000xxxx`; hot `libtlb_smmu` code, `.psram_ram` and the SRAM flash writer are copied to SRAM. (Earlier revisions said the ARM root runs from SRAM: only true of that hot code.) | `unix.ld`, `unix_rv.ld`; `nm` of both builds |
| The kernel image takes about 2.11 MB of flash on the ARM root (`0x10000000`–`0x1021d97c` for the arena-off 92-file `--all` baseline, 58 apps + 34 libraries and the µOS++ export table; 2.18 MB on the RISC-V root, ending at `0x1022ff20`). With the four paged fixtures seeded the image ends are `0x10260740` / `0x10272cf0` at arena off and `0x10264ec4` / `0x10277c30` with `code_arena_kb = 512`; with all ten paged/overlay fixtures at `code_arena_kb = 512` (102 seeded files) they end at `0x1028a784` / `0x1029dc70`. OpenOCD's `program` erases only the sectors it writes, so flash above the image survives a reflash. | `objdump -h`; `shell.sh` (`program $ELF verify`) |
| PSRAM (8 MB, QMI chip select 1) is mapped at `0x11000000` (cached) and `0x15000000` (uncached). Used today: 0–512 KB the L2 page tables (cached alias), 1–1.5 MB the library data windows (`docs/libraries.md`), on the ARM root 1.5–2.5 MB the apps' heap area, then the swap tier to 8 MB (nominal 5.5 MiB on ARM / 6.5 MiB on RISC-V; 1,400 / 1,656 usable 4 KB slots after the top 32 KiB bitmap, uncached alias, DMA; it was 1–8 MB, 7 MB, before the libraries). These sizes are with `code_arena_kb = 0` (arena off); a nonzero `code_arena_kb` inserts the executable arena plus a reserved 4 KB PSRAM staging slot and 16 B/page `code_page_t` metadata after the heap/library area, shifting `TLB_PSRAM_SWAP_OFF` and reducing nominal swap (active page-in staging is a 4 KB SRAM buffer). 512 KB–1 MB is the app area, which `sdbench` borrows a 64 KB block of. | `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `cmake/os-config.cmake` |
| Apps run privileged (ARM: MPU with `PRIVDEFENA`; RISC-V: M-mode, PMP entry 1 is RWX for all memory). Code may run from PSRAM or flash without protection changes. | `tlb_mpu.c`, `tlb_pmp_rv.c` |
| VRAM (`0x60000000`) is emulated: every load / store traps (about 2 µs). It can hold data but never code. | `tlb_emulate.c`, `tlb_emulate_rv.c` |
| `libtlb_smmu` already maps a direct ROM / flash pointer into VRAM (`TLB_MAP_DIRECT`, `TLB_SRC_DIRECT`): a fault copies the 4 KB page from the source into a frame; a clean page is dropped on eviction (only dirty pages are written back); a write to a private mapping is copy-on-write. | `posix.h`, `tlb_vma.c`, `tlb_core.c` (fill, `evict`) |
| At the time of this design, no flash-write code existed in the project; the SRAM flash writer is now implemented (§9, steps 3–5). | `grep` |
| `max_procs` = 0 now (optional cap; OS-decided dynamic admission up to `MAX_PROC_SLOTS = 16`, pool-allocated descriptors) and `guest_max_tasks` = 6 (dynamic guest task allocation independent of slots) (`os_config.json`; `MAX_PROCS`, `RV_MAX_TASKS`; mailbox at `0x2007F000`, 1 KB: 72 B + 80 B per task), 8 terminal channels, 16 address spaces (`TLB_MAX_SPACES`). See `code-vmem-smmu.md` §3.1.3.1/§11. | `os_config.json`, `main.cpp`, `guest_bridge.h`, `rv_bridge.h`, `tlb_smmu.h` |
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
  400 ms), programming a 256 B page about 1 ms. *Measured (the board's
  Puya chip, JEDEC `85 20 18`; `flash ls` shows them): one sector (erase
  and 16 pages, one XIP-off call, Core 0's interrupts off) up to 81 ms.
  Core 1 is parked around each XIP-off call only (at most one sector),
  not for a whole transaction: up to 81 ms (it was up to 742 ms when a
  48 KB app was cached in one park). Between the calls it runs; nothing
  reads the sectors being written until the transaction ends. A park that
  fails (a guest that does not reach its supervisor within 500 ms)
  abandons the rest of the write, which leaves the store as a power cut
  would.* During an erase the whole
  board is frozen; the UART's 32-byte receive FIFO overflows after about
  3 ms at 115200 baud, so typed input can be lost.

**Consequence:** flash is written rarely: when an app is new or its file
changed (the code cache, Section 6.2), and by `flash put`; never on the
`exec` of an app already cached; and in small steps with the system running
in between.

# 3. The new memory picture

The maps of SRAM, PSRAM, flash and VRAM, with today's addresses and what
this design adds, are in the section *Memory map: general configuration
and use* at the end of this document.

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
*As implemented: `load_no_init` is unchanged; patch 0004 adds
`reloc::load_split_no_init` and patch 0005 `reloc::load_split_set_no_init`
(a library group), each with a code area and a data area; patch 0006 adds
`ext_first`; patch 0007 adds `measure_split_set_no_init` and
`load_split_set_stream_no_init`, streaming code from a `byte_source` to a
run-address sink (the flash extent) without a full code buffer.*

Pointers between the two areas are plain absolute or PC-relative values:
ARM uses `R_ARM_ABS32` literals (`-mlong-calls`), RISC-V `auipc` pairs that
reach ±2 GB (`-mcmodel=medany`), so code in flash or PSRAM and data in SRAM
or PSRAM are no problem.

## 4.2 The PSRAM app area (512 KB)

- `0x11080000`–`0x110FFFFF`: the gap between the page tables and the
  library windows (implemented, `app_area_*` in `os_config.json`;
  `sdbench` borrows a 64 KB block of it). The swap tier kept its 7 MB until
  the libraries took 512 KB of it (option A: 6.5 MB).
- Two uses, one first-fit allocator (32-byte granularity, under a mutex):
  - the **code of a loaded app** (not in flash yet, or not cacheable:
    Section 6.2), freed when it ends;
  - the **globals of each app in the flash cache**, a fixed block per app,
    kept as long as the app stays in the cache.

  *As implemented: two allocators, a fixed split: the first 256 KB for
  fallback RAM-loaded code and temporary streaming buffers, the last
  256 KB (`Cache Data`) for the cached apps' globals. Cached apps no
  longer copy their code or whole file into this first part; SCL patch
  0007 streams code from the FAT `byte_source` straight to the flash
  extent.*
- Accessed through the **cached** alias only, so both cores see the same
  bytes; the swap DMA uses the uncached alias of other addresses.
- **Fallback path:** the file is read into the top of the largest free
  block (without PSRAM, into the SRAM pool's largest free block). The
  normal cache path opens it as a FAT `byte_source` and streams relocation
  directly to flash; an app's libraries use their flash XIP copies
  (`libraries.md`).

## 4.3 Speed

Code in flash or PSRAM is fetched through the 16 KB XIP cache, which it
shares with the kernel's code (flash) and the page tables (PSRAM). A loop
that fits in the cache runs at full speed; code that does not waits for the
QSPI bus. The globals of an app in the flash cache are in PSRAM, behind the
same cache; its stack and heap are in SRAM. To be measured (Section 11):
MAT-ARM, CPPEH and the self-test, with code in SRAM, PSRAM and flash. An app
that needs SRAM speed could ask for it (`UNIX_CODE_IN_SRAM`, Section 5.2): it
would then be loaded entirely into the pool, as today, and never cached.
*Implemented: `UNIX_APP_NEEDS (.flags = UNIX_CODE_IN_SRAM)`; such an app
has no libraries (they need the app area).*

## 4.4 Code-VMEM paged apps and overlays

The code-treatment layer extends the app store and PSRAM layout described
above without replacing the normal Flash code cache. A normal app still
streams into one `FK_APP` extent and executes XIP; `UNIX_CODE_IN_SRAM`
remains the whole-app SRAM block. A paged app (`UNIX_CODE_PAGED`) is a
single-module, page-separated native or guest app whose code is linked into
a persistent `FK_APP` extent in the same app store, but with the
`flash_obj_hdr` marked `paged = 1` and additional metadata:

- `code_off` points at the linked page images (4 KB-page aligned images
  placed for a fixed `code_base` inside the executable arena);
- `data_off`/initial globals are copied into a persistent PSRAM `Cache
  Data` block (`data_blk`/`data_bytes_mem`), exactly like other cached apps;
- `page_crc_off`/`page_crc_count` hold a persistent **per-page CRC-32
  manifest** (`page_crc_count = span_pages`), verified on every Flash
  page-in and by `flash check`;
- `code_base`, `rx_pages`, `span_pages`, `overlay_pages` and needs describe
  the arena span and fixed/RX page layout. `cache_lookup()`/`cache_current()`
  skip paged entries for normal app loading; `flash_check()` validates all
  paged bounds and every page CRC. Stale paged entries from another
  build/root/layout are dropped at boot before validation.

The first `exec` of a paged app stream-links it directly from the FAT
`byte_source` with SCL patch 0007 (same `measure_split_set_no_init()` /
`load_split_set_stream_no_init()` path as cached apps), allocates its
persistent extent and `Cache Data` globals block, and reserves a contiguous
span in the PSRAM executable code arena. Later runs reuse the entry and
fixed `code_base` span via `code_vmem_alloc_span_at_isa()` (or allocate a
new span/extent if the span is busy). On page-in, the OS validates the
page's CRC manifest, copies the page from the XIP view through the 4 KB SRAM
`s_code_stage` into the cached PSRAM arena (clean/invalidate + barriers),
verifies the installed bytes, and marks the page resident; the FPU/CPU then
executes it normally from cached PSRAM. Fixed `.rodata`/`.unix_needs`/exidx
pages stay resident and pinned; RX pages start as trap stubs and can be
reclaimed back to stubs under `code limit N` LRU pressure and refilled on
the next fetch. Exit/kill frees the live arena span/backing token/
descriptors while the persistent Flash entry and `Cache Data` block remain
cached for later runs. `code_arena_kb = 0` disables the runtime; the old
PSRAM-backed `paged_load()` remains the fallback when the Flash cache is
unavailable.

Overlays use the same store machinery per image: the base paged app reserves
trailing window pages with ABI v2 `.overlay_pages`; each `UNIX_CODE_OVERLAY`
image is a self-contained read-only page-separated ELF (no writable data,
no `.lib` imports) looked up or stream-linked by `sys_overlay_load()` (guest
RPC `RV_RPC_OVERLAY_LOAD = 31`) into its **own** `FK_APP` extent marked
`overlay = 1` with the same per-page CRC manifest and `code_base` equal to
the parent's window address. `code_vmem_remap_pages()` replaces the window
with stubs/new backing, fixed overlay pages are installed/pinned, and its
entry (`overlay_entry`, fallback `app_entry`) is returned. Switching
releases the old overlay backing token; old pointers become invalid;
reloading the active overlay returns the same entry without relinking or
duplicate directory entries; overlay loads and shell Flash-store mutations
are serialized; active extents are protected from eviction. A guest overlay
load that needs a Flash write parks in its supervisor wait loop on
`sup_halt_req` while Core 0 handles the XIP-off write. The overlay family
`paged-overlay-{arm,riscv}` + `paged-ovl-{a,b}-{arm,riscv}` runs A→B→A with
cached reload and prints `PAGED OVERLAY OK`.

Memory/storage accounting: the paged code arena (current `code_arena_kb =
512` = 128 pages, plus `CODE_ARENA_META_KB = 8 KB` rounded for a reserved
4 KB PSRAM staging slot + 16 B/page `code_page_t` descriptors) is inserted
after the library windows and ARM heap area and before the PSRAM swap tier,
shifting `TLB_PSRAM_SWAP_OFF` and reducing nominal swap from 5.5/6.5 MB to
5.0/6.0 MB. Active page-in staging is the separate 4 KB SRAM `s_code_stage`,
which reduces the shared SRAM arena by 4 KB (384/340 KB, 96/85 frames at
current configuration; 388/344 KB, 97/86 frames arena off). Paged/overlay
entries share the 12 MB app store and 255-entry directory with ordinary
apps/libraries and are reused across reboots of the same build; `flash
check`, `codetest`, `code info|stats|limit|evict|reset` and `free` expose
their state. The reserved 4 KB PSRAM staging slot is currently unused;
general arbitrary-layout SCL paging, `.lib` modules in paged apps, PSRAM/SD
code backing tiers and dynamic reclamation remain future work
(`code-vmem-smmu.md` §11).

# 5. Variable-size slots

## 5.1 The process pool

- `s_procs[4]` (192,128 B on ARM) splits into a **process table** (bookkeeping
  only: name, pid, threads, address space, input ring, C++ state; about
  0.6 KB per entry) and a **process pool**: one SRAM area of `POOL_KB`
  (CMake option; 184 KB on both roots to start with, the same SRAM as
  today). *As implemented: 912 B per entry on ARM, 864 B on RISC-V (the
  thread objects and the TLB space are most of it), and `os_config.json` keys
  `sram_pool_kb_arm` 260 / `sram_pool_kb_riscv` 216, in the shared `s_sram`
  arena (Section 9 and `dynamic_design.md` §10.5).*
- Each process takes **one contiguous block** from the pool at `exec`,
  sized from what it needs:

  ![One block of the SRAM pool per process](figures/pool-block.svg){width=100%}

  An app in the flash cache has its globals in the PSRAM app area, so its
  pool blocks are only heap and stack (separate blocks after step 3).

  and, only if it calls `thread_create`, a second block for the second
  thread's stack (allocated then; `thread_create` returns `-1` if the pool
  has no room).
- First fit, 32-byte granularity, neighbours merge on free, under a mutex.
  `free` shows the pool's use and its largest free block (fragmentation).
- `kMaxProcs` rises from 4 to **8**: the 8 terminal channels and the 16
  address spaces already allow it; `guest_max_tasks` rises to 8 (the task
  slots grow from 320 B to 640 B: the mailbox becomes 712 B of its 1 KB);
  `spawn` takes up to 8 names. *As implemented: 6 (Section 9).*

## 5.2 How an app says what it needs

libunix gets one macro; an app without it gets the defaults:

```c
#include "unix.h"
UNIX_APP_NEEDS (.stack = 8192, .heap = 32768, .thread_stack = 4096);
```

- It defines a small, read-only record `unix_needs_t` in a section of its
  own, `.unix_needs` (the loader reads it from the file, like the symbol
  table; the compiler marks the section allocated, so its 24 bytes are
  also placed, unused). Fields: a magic and version, `stack`, `heap`,
  `thread_stack`, and flags (`UNIX_CODE_IN_SRAM`, or 0).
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
takes about 24 KB from the pool (16 KB stack, 8 KB heap), so the 260 KB ARM
pool (216 KB RISC-V) holds many processes (admission is OS-decided at run
time up to `MAX_PROC_SLOTS = 16`; the `--all` self-test spawns 12
concurrent apps on both roots, each descriptor coming from the pool), with
room left; an app that needs 100 KB of heap can have it, alone. See
`code-vmem-smmu.md` §3.1.3.1.

# 6. Flash

## 6.1 The flash-safe writer (`flash_op`)

One function group in SRAM (`.text.ramfunc`, with `.data.ramfunc.d` state), used for every erase and program:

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

*As implemented (Section 9, steps 3 to 5): the writer is
`tlb_smmu/src/ports/flash_rp2350.cpp` in `.text.ramfunc`, one call per
sector (an erase and 16 page programs); a native Core 1 leaves scheduling
(`cpu_online`) and spins on a park flag, not a FIFO message; no swap lock
is needed (a swap transfer runs under `tlb_port_lock` with interrupts
masked); the QSPI pads, CS0's timing and CS1's registers are kept.*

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
   measure the app and per-app libraries with
   `reloc::measure_split_set_no_init()`, then stream code, constants,
   unwind table and streamed exports with
   `reloc::load_split_set_stream_no_init()` through a 4 KB sector sink
   directly into the extent; relocate writable sections in the PSRAM data
   block (using a temporary block for large fixed-VA data); write the
   directory entry last; then run it as on a hit. A changed file has
   another key: its old entry is dropped and its extent reused.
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
    *As implemented: `sys_flash_mmap` has no protection argument and is
    read-only; `sys_flash_mmap_rw` (a new entry at the end of the syscall
    table, so older apps still work) is the writable copy-on-write view.*

## 6.4 The app store

- 12 MB at `0x10400000`–`0x10FFFFFF` (`app_store_base`, `app_store_mb` in
  `os_config.json`; the
  start leaves the kernel room to grow and is erased by nobody else).
- **One store for all apps:** every cached app and every data file has its
  own **extent** in it, a run of 4 KB sectors (4 KB is the erase unit).
  Today's apps place 1 to 11 KB, so most take 1 to 3 sectors, and 12 MB
  holds far more apps than the directory lists. Several apps run from
  flash at the same time, each from its own extent, with its own globals
  block (PSRAM) and its own stack and heap (pool); the one-instance limit
  is per app.

  ![Flash: the kernel image and the app store](figures/mem-flash.svg){width=100%}
- **Format bump/cleanup:** the OS build id includes a store object-header
  format tag; at boot, directory entries whose object header cannot be read
  with the current `flash_obj_hdr` layout (for example from an older OS
  image after reflashing) are dropped in one power-cut-safe directory commit
  before cached apps are reserved or counted. A clean store gets no
  boot-time flash write. This prevents stale entries from breaking
  `flash check`, filling the directory, or forcing library files/apps to be
  recopied every boot after an OS update.
- **Directory:** **256 slots** of 64 bytes per copy, 16 KB (4 sectors), in two
  copies used alternately (32 KB); slot 0 is the superblock, leaving 255
  usable entries: entries {magic, kind (code / data file), name, key (size, CRC32, ISA,
  build id), flash offset and size, initial-`.data` offset and size, `.bss`
  size, PSRAM globals address, entry, init / fini ranges, exidx, the
  `unix_needs_t`, CRC}.
- **The entry is written last**, with its CRC, so a power cut during a fill
  leaves no half entry: an entry without a valid CRC is ignored and its
  extent is free space.
- **Dropping an entry** programs its state word to zero (flash bits go from
  1 to 0 without an erase). In the earlier per-entry update design, when the
  directory copy in use was full (255 entries written since it was erased),
  the live entries were copied to the other copy; as implemented below every
  change writes the whole other copy (4 sector erases per change).
  *As implemented: every change writes the whole other copy (4 sector
  erases per change), its superblock last; Section 9. An entry keeps a
  hash of the name; the name is in the extent's header. The superblock
  holds the CRC32 of each of the copy's 4 sectors: a copy is valid only if
  all match (a torn page 0 could otherwise keep a valid superblock and
  lose entries 1-3; found by `flash pctest`).*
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
| SCL (patches 0004–0007) | `load_split_no_init`, `load_split_set_no_init`: code/data split; `measure_split_set_no_init`, `load_split_set_stream_no_init`: streamed code/exidx/exports to a sink |
| `main.cpp` | process table + pool; the PSRAM app area; `exec` with the code cache; `flash`, `flash put`, `flash rm`, `flash clear`, `lib ls`, `lib rm`; `sys_flash_map`, `sys_flash_mmap`, `sys_flash_mmap_rw`; `free` shows pool, app area, store |
| new `tlb_smmu/src/ports/flash_rp2350.cpp` (SRAM) | the flash-safe writer (planned as `flash_op.c`); `mu_flash_cmd` (any SPI command, e.g. the JEDEC id) |
| `main.cpp` (planned as `app_store.cpp`) | Core 1 parking, the directory, extents, keys, build id |
| `rp2350_uos_smp.cpp` | app area constants; `sdbench` scratch from the app area |
| libunix | `UNIX_APP_NEEDS`, `unix_needs_t`; `sys_flash_map`, `sys_flash_mmap` |
| `unix_abi.h` | the two calls appended; `unix_needs_t` |
| `os_config.json` | `max_procs` 0 (dynamic, `MAX_PROC_SLOTS = 16`) and `guest_max_tasks` 6 (1..11, decoupled from `max_procs`) |
| `os_config.json` | `code_arena_kb` current `512` (`0` disables) (executable arena after the heap/library area; derived `CODE_ARENA_*`, shifts `TLB_PSRAM_SWAP_OFF` and generated `PSRAM_SWAP_MB_STR`; `code-vmem-smmu.md` §11) |
| `rv_sup`, `arm_sup` | park on `sup_halt_req` (for `flash_op`) |
| `os_config.json` | done: every size is a key there (`sram_pool_kb_arm`, `sram_pool_kb_riscv`, `default_heap_kb`, `app_store_mb`, `app_area_kb`, ..., including `code_arena_kb`, current `512`, `0` disables), `gen/os_config.h` at configure time; `app_image_kb` went at step 2 |
| tests | self-test: a big app (file > 40 KB, code > 24 KB), 8 processes, a cache miss then a hit (and after a changed file), a stale entry, `sys_flash_map` / `sys_flash_mmap`; host stream test compares streamed and RAM output on ARM/RISC-V/exidx/huge fixtures; the mixt scripts (optional `huge` fixture >300 KB code) |

# 9. Steps

1. **SCL two arenas** and the PSRAM app area: fallback loaded apps' code in
   PSRAM (cached code later streams to flash via patch 0007), globals and
   stacks still in a fixed-size pool block. Measure speed.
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
  resolve)`; each `reloc::area` has a buffer and a run address. (The
  streamed cache path uses patch 0007's
  `measure_split_set_no_init` / `load_split_set_stream_no_init`.)
- `main.cpp`: the PSRAM app area (`kAppAreaBase` `0x11080000`, 512 KB; a
  table of up to 96 used blocks (`app_area_blocks`), first fit); `exec`'s
  fallback reads the file into the top of the largest free gap, places the
  code at its bottom (the gap then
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

**Step 2, as implemented** (board, `--all`: ARM 145 pass / 0 fail / 0 skipped, RISC-V 141 pass / 0 fail):

- **Process admission** was fixed at 6 in the first step-2 build (8 apps of
  16 KB stack each did not fit the pool without PSRAM). It is now dynamic
  up to `MAX_PROC_SLOTS = 16` (`max_procs` 0 optional cap), descriptors come
  from the SRAM pool, `guest_max_tasks` 6 (mailbox 552 B) and guest tasks
  are decoupled from process slots; the `--all` self-test spawns 12
  concurrent apps on both roots (`code-vmem-smmu.md` §3.1.3.1/§11).
- `os_config.json`: `app_image_kb` is gone; `default_stack_kb` 16,
  `thread_stack_kb` 4, `default_heap_kb` 8; the pool is per root,
  `sram_pool_kb_arm` 184 and `sram_pool_kb_riscv` 164 at step 2 (later
  moved to 260 / 216 in the shared arena; so the RISC-V µOS++ heap keeps
  the rest of RAM: 53,168 B then, 44,976 B after steps 3–5, 50,992 B
  before the 12 KB main-thread stack, 53,968 B now). libtlb_smmu's thread
  binds are sized from the file: `TLB_MAX_THREAD_BINDS` =
  `MAX_PROC_SLOTS × (2 + uos_threads_per_proc)` = 64 (configure refuses
  more than 64).
- `main.cpp`: the process table entry is bookkeeping only (2,980 B on
  ARM, 2,932 B on RISC-V at step 2; 912 / 864 B now; the threads'
  `os::rtos::thread` objects, the
  TLB space and the input ring are most of it). One allocator serves the
  PSRAM app area and the SRAM pool (`blk_area_t`: first fit, a sorted
  table of used blocks, alignment per area: 32 B for the pool; up to
  `MAX_PROC_SLOTS × 11 + 8` pool blocks: one descriptor, globals + heap,
  stack, second thread's stack and 7 grown heap regions per process).
- `exec`: the needs come from the file (`elf_needs`: the `.unix_needs`
  section by name, magic and version checked; a field left 0 takes the
  default; stacks capped at 64 KB; heap capped at the pool size; both ISAs
  have an allocator/heap). On the cached path the app's globals go to a
  PSRAM `Cache Data` block (or library window/fixed VA), while heap and main
  stack are separate SRAM pool blocks. On the PSRAM fallback path the process
  takes two pool blocks, globals + heap and the main stack: one below 8 KB
  from the highest gap that fits, a bigger one first fit from the bottom;
  globals + heap from the PSRAM heap area when the pool has no gap (ARM root;
  `dynamic_design.md` §10).
  Without PSRAM the file is read into the pool's largest free block, the
  loader places everything from its start, and the block shrinks to what
  was placed + heap + stack. `exec` refuses an app that does not fit,
  naming what it needs and the largest free block.
- The second thread's stack is a pool block taken at `thread_create`
  (`-1` when the pool has no room) and freed at `thread_join` or when the
  process ends. Every block of a process is freed when it is reaped.
- `rx` / `tx` borrow the pool's largest free block (no longer a free
  slot), shrunk to the file. `xfer.py` stops above the smaller configured
  pool (216 KB = 221,184 B); the seed limit is the app store size (12 MB;
  cached code streams from FAT to flash).
- `free`: the line for the TLB frames is now `TLB Frames`; a new `Proc
  Pool` line shows the pool's use and its largest free block.
- `UNIX_APP_NEEDS` and `unix_needs_t` in libunix / `unix_abi.h`;
  `uosapi-arm.elf` declared a 16 KB heap (its threads' stacks; since the
  growing heap below, it no longer needs to).
- Self-test: 6 `case` apps at once (3 native, 3 guests), then `kill all`
  and the pool empty again (4 checks); "zero leaked SRAM pool blocks" (1).
  The record's `flags` field: `UNIX_CODE_IN_SRAM` (added after step 5).

**After step 2: the heap grows, and overflows into PSRAM** (asked for
after step 2; board, `--all`: ARM 148 pass, RISC-V 141 pass):

- A native app's heap starts with its declared or default size (8 KB) in
  its pool block. When `malloc` (or `new`, or a µOS++ object of the app)
  finds no room, the OS adds a region: a block twice as big as the last
  one (8, 16, 32 KB, ...; at least what the call needs), up to 7 regions.
  A region that is entirely free again goes back at once, so memory an
  app no longer uses serves the others. All of them go back when the app
  ends.
- Regions come from the SRAM pool first; when it has no room, from the
  **PSRAM heap area**: 1 MB (`psram_heap_kb`) at `0x11180000`, right after
  the library windows, taken from the swap tier, which now starts at
  2.5 MB on the ARM root (5.5 MiB nominal, 1,400 usable 4 KB slots after the top bitmap). These sizes are with `code_arena_kb = 0` (arena off); a nonzero `code_arena_kb` inserts the executable arena, a reserved 4 KB PSRAM staging slot and 16-byte-per-page `code_page_t` metadata after the heap/library area (`CODE_ARENA_META_KB`), shifting `TLB_PSRAM_SWAP_OFF` and reducing nominal swap (active page-in staging is a 4 KB SRAM buffer). PSRAM is slower than SRAM
  (it shares the 16 KB XIP cache with code) but much faster than VRAM.
- The 1 MB PSRAM heap area exists on the ARM root only; the RISC-V root
  keeps that MB as swap (6.5 MiB nominal, 1,656 usable slots). Both roots' native apps have growing heaps (RISC-V from the SRAM pool only, up
  to 7 regions) and guests grow up to 4 extra regions via `RV_RPC_HEAP_GROW`
  (pool, then PSRAM heap on the ARM root).
- The pool now takes the µOS++ kernel lock on the ARM root (the heap grows
  inside it, where a mutex cannot be taken); the RISC-V root keeps the
  pool's mutex.
- `free` shows a `PSRAM Heap` line. `UNIX_APP_NEEDS (.heap)` is now the
  starting size; `uosapi-arm.elf` no longer declares one and checks that
  its heap grows (6 x 8 KB, then 40,000 B). The ARM self-test checks a
  growth from the pool, one into PSRAM, and that both go back (3 checks).
- A cost of the 1 MB: `mat-arm`'s 6.4 MB working set fitted the 6.5 MB
  swap tier; on the ARM root about 0.9 MB of it now spills to the SD card.

**Steps 3 to 5, as implemented** (board, `--all`: ARM 157 pass / 0 fail,
RISC-V 150 pass / 0 fail):

- **The writer** (`tlb_smmu/src/ports/flash_rp2350.cpp`, both ISAs, in
  SRAM): `mu_flash_run (ops, n)` does a list of erases and page programs
  in one XIP-off stretch, with the boot ROM's functions (as the pico-sdk
  does on the RP2350): interrupts off, the XIP cache cleaned, the QSPI
  pads, CS0's timing and CS1's (PSRAM) five registers kept;
  `connect_internal_flash`, `flash_exit_xip`, the erases and programs,
  `flash_flush_cache`; back into XIP with the boot ROM's XIP setup code
  (a copy of boot RAM), else `flash_enter_cmd_xip`; the registers put back.
  The shell calls it once per 4 KB sector (one erase, 16 page programs), so
  interrupts run between sectors.
- **A transaction** (`flash_txn_begin` / `flash_txn_end` in `main.cpp`):
  the flash mutex, the SCL loader mutex, a 4 KB staging sector borrowed
  from the SRAM pool (the source may be PSRAM, which is off while flash is
  written), and Core 1 parked:
  - native Core 1: taken out of scheduling (`cpu_online (1, false)`), then,
    once its idle thread runs, it spins in SRAM with interrupts masked on a
    park flag (`tlb_uos_core1_park_request` / `_acked` / `_release`);
  - a guest on Core 1: the supervisor's `sup_halt_req` handshake, which is
    now a pause (the supervisor spins until it is cleared, then goes on). A
    guest's RPC no longer fails when `sup_halt_req` is set: it used to, so a
    pause that came while a guest was in a trapped VRAM access killed it.
    If the guest does not reach its supervisor loop within 500 ms, the
    write is not done and the app loads the usual way.
  The swap needs no extra lock: a page-in or page-out, its DMA included,
  runs under `tlb_port_lock` with interrupts masked.
- **The app store** (12 MB at `0x10400000`): besides `FK_APP`,
  `FK_DATA`, `FK_LIBFILE` and per-slot `FK_LIBUNIT`, a marked
  `.unix_share` library is one global `FK_LIBSHARE` entry (code + data
  template + fixed VRAM data VA, `docs/libraries.md`): two directory copies of 16 KB
  (256 × 64 B slots; slot 0 is a superblock with a generation number, leaving
  255 usable entries).
  **Differs from Section 6.4:** every change (an entry added or dropped)
  writes the whole other copy, its superblock last, and the newer valid
  copy wins at boot: 4 sector erases per change, not per 256 changes.
  The superblock (format 2) holds the CRC32 of each of the 4 sectors; a
  copy is valid only if all match. Format 1 (no sector CRCs, written
  before) is still read; the next change replaces it.
- **Power cuts, tested** (`flash pctest`, by hand): a data file's put
  and its rm are cut at every flash operation in turn (187 points: each
  sector erase and page program). The cut operation is torn (a page
  programmed only in part; an erase that leaves some old bits), the rest
  never happen; then the store is read again as at a power-on. Each time:
  `flash check` passes, every other entry is unchanged, the file is whole
  or absent. Both roots pass. A real power cut during the boot self-test
  was also followed by a clean boot (187 checks).
- **Store full, tested** (`flash evtest`, by hand: about 60 directory
  writes): 50 different apps (never more than 48 app entries; the oldest
  evicted; the newest a hit; the cache on), then the extent area limited
  to 4 extents (8 more apps fit only by evicting). A full directory (data
  files take entries too) evicts an app as well.
  Extents follow at 32 KB, 4 KB aligned, first fit; the store's last
  sector is the writer's scratch sector (`flash test`). When the store is
  full, the oldest app entry that is not running is dropped.
- **An extent**: a header sector (`flash_obj_hdr`: the name, the key, the
  offsets of code, initial globals, constructors, destructors and unwind
  tables, the app's needs, and the size and CRC32 of each library file it
  was linked with), then the libraries' and the app's code, then the
  initial globals image.
- **The key**: the file's size and CRC32, its ISA, and the build id, an
  FNV-1a hash of the OS's export tables (`g_lib_exports`, `g_app_exports`,
  the µOS++ wrappers and exports) and of the guest supervisor's binary. A
  library that changed (size or CRC) also makes a miss.
- **The PSRAM app area is split**: the first 256 KB is fallback RAM code
  and temporary streaming workspace (FAT cluster map, SCL chunk sink,
  exidx scratch), the last 256 KB (`Cache Data` in `free`) holds cached
  apps' globals blocks. Cached app code streams into flash (patch 0007),
  so it is not limited by the first half. Each cached app has its block
  there, recorded in its entry and reserved again at boot; above 48 cached
  apps the cache stays off until `flash clear`.
- **`exec`, miss:** the app is opened as a FAT `byte_source`; libraries
  are scanned and measured, units are streamed into their extents, and the
  app group is measured with `measure_split_set_no_init()` then streamed
  with `load_split_set_stream_no_init()` (code/exports to the extent,
  writable sections into the PSRAM globals block). Temporary buffers
  (workspace, 4 KB sink sector, SCL scratch, exidx entries, cluster map)
  are borrowed from PSRAM/SRAM; the shell prints `caching NAME in flash`.
  **Hit:** the initial globals are copied into the block, separate pool
  blocks hold the heap and the main stack, and the app runs from flash. One instance
  runs from flash at a time: a second one uses the PSRAM fallback.
- **Data files:** `flash put FILE [NAME]`, `flash rm`, `flash clear`, and
  `flash` lists the store. Apps (and guests, through two new RPCs):
  `sys_flash_map` gives the XIP address, `sys_flash_mmap` a private
  read-only VRAM view (`TLB_MAP_DIRECT`).
- **RAM:** the ARM root's main thread (the shell, which runs the loader
  and the cache) has a 16 KB stack (`unix.ld` gives the µOS++ heap 32 KB);
  the RISC-V root keeps 8 KB. The large temporaries (object headers,
  library link results, the staging sector) are borrowed from the SRAM pool
  while in use (`pool_tmp<T>`): as statics they had cut the RISC-V root's
  µOS++ heap to 20 KB, and it ran out at boot (`bad_alloc`).
- **A guest's unhandled fault** ends that task (exit −99) and `arm_sup`
  goes on, as `rv_sup` already did; it used to park Core 1 for good, so
  later guests never started and `kill` waited forever. A flash park that
  times out, and a `kill` still waiting after 3 s, print the supervisor's
  state (`[guest] ...`).
- **A cached app's globals block belongs to its entry** from the entry's
  creation (or its reservation at boot) until the entry is dropped; it
  stays reserved while the app is not running. *It used to be freed when
  the app ended, so another app's entry could get the same block, and
  dropping one of them freed the other's live globals (a crash on the
  board).* An entry whose block cannot be reserved at boot (an overlap
  left by that bug) is not used, and is replaced or evicted later.
- **A changed file replaces its entry:** a miss drops the older entries of
  the same name (not running) in the same directory write as the new one,
  and frees their blocks. *Before, each changed file or kernel rebuild
  added an entry, until the 48-app limit turned the cache off.*
- **A second instance** of an app that runs from flash is loaded the usual
  way, and adds no entry.
- **Paged and overlay entries:** `UNIX_CODE_PAGED` base apps and
  `UNIX_CODE_OVERLAY` images also live in the app store as `FK_APP`
  extents, distinguished by header fields `paged = 1`, `overlay = 1`
  (overlays only), `overlay_pages` (base window) and `page_crc_off`/
  `page_crc_count` per-page CRC manifests. Normal `cache_lookup()`/
  `cache_current()` skip paged entries; paged/overlay loads use their own
  layout/CRC validation and reuse entries by file key/ISA/build/window
  address. `flash check` validates their bounds and every page CRC, and
  stale build/root/layout entries are dropped at boot. See §4.4 for the
  full code-VMEM lifecycle.
- **The self-test** (`--all`) checks, after the writer: a hit for
  `calc-arm.elf` cached by an earlier boot of the same image (skipped on
  the first boot after a flash); a miss then a hit; a changed app file
  (a miss, one entry left, a hit); a changed library (a miss, a hit, a
  miss once restored); and the data file calls from `fmap-arm.elf` and
  `fmap-riscv.elf`. It leaves `calc-arm.elf` cached.

# 10. Limits that remain

- An app runs from flash one instance at a time; a second instance is
  loaded into PSRAM.
- The first `exec` of a new or changed app is slower (the flash write);
  after a kernel rebuild every cached app is written again once.
- Writing flash freezes the board for up to about 45 ms per sector (more for
  a slow erase); typed input during a cache fill can be lost.
- Code in flash or PSRAM is slower than in SRAM when it does not fit in the
  16 KB cache, which it shares with the kernel.
- The SRAM pool still bounds the sum of all stacks (up to 324 KB on ARM,
  280 KB on RISC-V, taken from the TLB frames). Native heaps on both roots
  grow from the SRAM pool (up to 7 regions; ARM can also use the 1 MB PSRAM
  heap area). A guest's heap grows too: `rv_sup` / `arm_sup` ask Core 0 for
  up to 4 regions (`RV_RPC_HEAP_GROW`), taken the same way.
- Code can never run from VRAM (the opt-in executable code arena is ordinary PSRAM, outside VRAM; `code-vmem-smmu.md` §11). Native apps remain privileged and can write their own physical SRAM/PSRAM; hardware W^X/per-app code isolation and a per-app MPU/PMP policy are not enforced yet.
- **Paged/overlay limits:** paged apps are single-module with page-separated `.text`/`.rodata` (every function on a 4 KB boundary), no `.lib` imports, and the whole `span_pages + overlay_pages` must fit `CODE_ARENA_PAGES` (128 pages at current 512 KB arena); overlays are read-only self-contained code/rodata, old overlay pointers become invalid after switching, and only the Flash app-store extent is implemented as code backing (no PSRAM/SD code tiers yet). `code_arena_kb = 0` disables the runtime and restores non-paged paths; the reserved 4 KB PSRAM staging slot is unused and can be reclaimed. See §4.4 and `code-vmem-smmu.md` §11.
- Dynamic process admission is implemented up to `MAX_PROC_SLOTS = 16` (pool descriptors, runtime library windows, decoupled guest tasks, optional `max_procs` cap default 0; `code-vmem-smmu.md` §3.1.3.1/§11).
- The PSRAM swap sizes above are the arena-off baseline (`code_arena_kb = 0`); the current tree enables `code_arena_kb = 512` (5.0 MB ARM / 6.0 MB RISC-V swap), and enabling the code arena plus its metadata reduces the swap tier.
- The writer uses the standard 4 KB erase and 256 B program commands
  through the boot ROM, whatever the chip; its JEDEC id gives only its size.

# 11. What the OS finds out by itself (no probe needed)

The system never depends on a debug probe: OpenOCD only flashes the kernel
image. Everything `flash_op` needs, the OS reads on the board itself:

1. **The QMI settings**: the writer reads the QSPI pads, CS0's timing and
   CS1's (PSRAM) five registers right before each write, keeps them in
   SRAM, and writes them back after (as the pico-sdk does). Flash goes back
   into XIP through the boot ROM's own XIP setup code (a copy of boot RAM),
   or `flash_enter_cmd_xip` when there is none, so the read mode the boot
   chose is set again.
2. **The flash chip's JEDEC id**: done. Command `0x9F` through the QMI's
   direct mode (`mu_flash_cmd`), at boot: printed (`Flash: JEDEC ef 40 18,
   16 MB`-style) and shown by `uname`; the size is 2^capacity byte. A
   store that does not fit in the chip is refused.
3. **The mailbox** (computed): 72 B + 80 B per task slot: 392 B with 4
   slots, 552 B with the 6 of step 2, within the 1 KB at `0x2007F000`.
4. **Speed:** `bench APP` runs an app with its code in flash (the cache),
   PSRAM and SRAM (best of N; run time, and exec time with loading).
   Measured on the RISC-V root: `mat-riscv.elf` 21.98 s (flash), 20.80 s
   (PSRAM), 13.81 s (SRAM); `mat-arm.elf` 24.7 s from SRAM (ARM root).
   Flash and PSRAM code share the 16 KB XIP cache with MAT's PSRAM
   data. Small apps (`big-*`, `cppeh-arm`: 16-49 ms) show no difference:
   their time is printing.

# 12. Decided, and still open

| Question | |
|---|---|
| How code gets into flash | **decided:** automatic code cache at `exec` |
| Flash in the VRAM machinery | **done:** VRAM views of data files in flash: read-only (`sys_flash_mmap`) and copy-on-write (`sys_flash_mmap_rw`) |
| PSRAM | **decided:** swap tier kept at 7 MB, then 6.5 MB for the library windows (option A, done), then 5.5 MB on the ARM root for the apps' 1 MB heap area (done). The current tree enables `code_arena_kb = 512`, giving 5.0 MB ARM / 6.0 MB RISC-V swap; with `code_arena_kb = 0` (arena off) these remain the 5.5 / 6.5 MiB baseline sizes (1,400 / 1,656 usable 4 KB slots after the top 32 KiB bitmap). A nonzero code arena + reserved 4 KB PSRAM staging slot/16 B-per-page metadata is inserted before swap and reduces it (active page-in staging is a 4 KB SRAM buffer) |
| App store location and size | **done:** `0x10400000`, 12 MB, shared by all apps |
| Directory | **decided:** 256 × 64 B slots per 16 KB copy including the superblock (255 usable entries for apps and data files) |
| Default needs of an app | **decided:** main stack 16 KB, heap 8 KB, second-thread stack 4 KB |
| Pool size | **decided history:** 184 KB on ARM, 164 KB on RISC-V, then 204 KB and 212 KB on 18 December 2026; current as-implemented form is the shared SRAM arena 388/344 KB (97/86 frames) with arena off, or 384/340 KB (96/85 frames) with current `code_arena_kb = 512`, and a pool up to 324/280 KB (`docs/dynamic_design.md` §10.5, `os_config.json` `sram_pool_kb_*`) |
| Max processes | **implementation:** dynamic up to `MAX_PROC_SLOTS = 16` (`max_procs = 0` optional cap; pool-allocated descriptors, runtime library windows and dynamic guest tasks; `code-vmem-smmu.md` §3.1.3.1/§11) |
| Code treatment | **implemented:** normal streamed Flash XIP cache; `UNIX_CODE_IN_SRAM` whole-app SRAM block; `UNIX_CODE_PAGED` 512 KB PSRAM executable arena backed by persistent Flash extents with per-page CRC-32 manifests, SRAM staging, LRU eviction/refill, cached `code_base` reuse and guest `RV_RPC_CODE_FAULT`; Level-2A overlays (`UNIX_CODE_OVERLAY`, `.overlay_pages`, `sys_overlay_load`, `RV_RPC_OVERLAY_LOAD`, `code_vmem_remap_pages`, A/B/A fixtures). Remaining: arbitrary-layout SCL paging, `.lib` modules in paged apps, PSRAM/SD code backings and privileged-app W^X (`code-vmem-smmu.md` §11) |


# Before step 2: libraries in flash, the µOS++ API, newlib (agreed design; the µOS++ API and stage A of the libraries are implemented)

**Libraries, stage A (implemented, `libraries.md`):** `.lib` files on the
SD card, loaded at each exec. Their code comes after the app's code in
the PSRAM app-area block or, with the flash store, in their own per-slot
extent; globals go in the slot's 64 KB PSRAM window. Stage B (the flash
writer) is done (step 3). Stage C is implemented too: `FK_LIBUNIT`
per-slot units are cached in flash and a cached app carries its per-app
libraries in its `FK_APP` extent; self-contained `.unix_share` libraries
use one global fixed-VA `FK_LIBSHARE` entry per ISA. Newlib is built as
`libc-arm.lib` / `libc-riscv.lib` per-slot libraries, and `lib ls` /
`lib rm NAME` manage files, units and linked apps. Differences from the
plan below, as agreed:
- **Cycles are supported.** Mutually importing libraries are loaded as one
  group (SCL patch 0005).
- **Each library gets its own copy per process** on the legacy per-slot
  path; self-contained libraries marked `.unix_share` are one global
  `FK_LIBSHARE` fixed-VA entry per ISA (`docs/libraries.md`).
- **The RISC-V root has libraries too** (including C++ runtime/exception
  libraries; `libs/Makefile` builds both ISAs).

Replaces the earlier mutex/semaphore proposal: apps get the whole µOS++
API instead.

## Ground rules (agreed)

- The OS: code in flash (XIP), data in SRAM; it does not use VRAM.
- Apps and libraries: code and constants in flash, each at its own flash
  address (no MMU: code cannot run from VRAM). Ordinary library data lives
  in the slot's PSRAM window; marked `.unix_share` libraries map their
  writable data at fixed VRAM VAs privately per ASID (code still XIP in
  flash, never VRAM).
- Direct memory (SRAM, PSRAM at its cached address) holds `.data`, `.bss`,
  stacks and the heap. VRAM (trapped, about 2 µs an access) holds what an
  app asks for explicitly (`mmap`, `sys_vmalloc`, `.vram_bss`) and, in the
  later `.unix_share` flavor, private fixed-VA shared-library data pages:
  data bigger than direct memory, or used rarely or in bulk (`sys_vread` /
  `sys_vwrite`); a guide: above about 32 KB a buffer.
- ARM first; RISC-V later (the design works for both).

## Libraries: built `-r`, linked per slot

- **Build:** like an app, `gcc -r` (`ET_REL`), `-mlong-calls`, no
  `-fPIC`. A library is a `.lib` file (`name-arm.lib`, `name-riscv.lib`) with its exports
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
  one copy per live process slot (dynamic, up to `MAX_PROC_SLOTS = 16`); the 12 MB store holds plenty.
- **Libraries that use libraries:** linked for the same slot, so their
  addresses are fixed too; the loader orders them by their imports and
  groups cycles into one unit. Later, self-contained libraries carrying
  `.unix_share` gained the global fixed-VA `FK_LIBSHARE` flavor
  (`docs/libraries.md`, `PIC.md` §8.8).

## Deploying, loading, unloading

- **Deploy (like now):** `shell.sh` puts the `.lib` files on the SD card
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

## The µOS++ API for apps (native apps): implemented

Native `.ELF` apps on the ARM root use µOS++ directly: its C++ classes
(`os::rtos::thread`, `mutex`, `semaphore`, `event_flags`,
`message_queue`, `memory_pool`, `timer`, `condition_variable`, the
clocks, `this_thread`) and its C API (`os_*`).

- **The export table.** `cmake/gen-uos-exports.py` reads the global
  symbols of the kernel's µOS++ objects (`src/rtos`, `src/libcpp`,
  `src/memory`, `src/utils`) and writes `gen/uos_exports.S`: name and
  address, sorted. That is 661 symbols on ARM. `exec` looks names up by
  binary search, after the OS's own table (`g_app_exports`) and the
  wrappers (below). The table keeps the whole API in the image: +72 KB
  of flash on ARM. The RISC-V root builds the table but does not use it,
  so the linker drops it.
- **Building an app.** The app is compiled with the kernel's µOS++
  headers and the definitions that set its object layouts:
  `ARM_UOS_APP_FLAGS` in `tests/rp2350-unix-mixt/elf-app.mk`. That is
  `ARM_FLAGS` without `-ffreestanding` (the µOS++ headers need the
  hosted C++ headers), plus the defines and include paths of the kernel
  build. The app is therefore tied to the kernel build it was compiled
  against; a build-id check at `exec` is not done yet.
- **Guests** (the other ISA on Core 1) have no µOS++ API: µOS++ runs on
  Core 0, in the root's ISA.
- **Test app:** `uosapi-arm.elf` (`tests/rp2350-unix-mixt/uosapi/`), in the
  boot self-test on the ARM root (`--all`). It checks:
  - the sync objects, the clock and the C API;
  - four kinds of thread, each of which must answer `getpid` and
    `sys_getasid` as the app does:
    - a thread on the stack;
    - a `thread_inclusive`;
    - `new` / `delete`;
    - `os_thread_new` / `os_thread_delete`;
  - it exits with a thread and a periodic timer still running.

  The self-test then checks that the OS heap holds the same bytes as
  before, and that no process has a µOS++ thread left.

## What the OS does for an app's µOS++ objects

The agreed design was to record every object an app creates and destroy
the records at `kill`. Reading µOS++ showed two problems with that:

- **Records can go stale.** `thread`, `message_queue` and `memory_pool`
  have virtual destructors. A `delete` of such an object goes through
  the kernel's vtable, not through the app's imports, so a destructor
  wrapper does not see it. The record would then point at freed memory.
- **Records are not needed.** The objects live in the app's own memory:
  on its stack, in its globals, or on its heap. After its threads are
  gone, nothing in the OS points at an object, except running timers.

So the OS keeps no record per object. It does three things instead; all
of them are OS code, with no µOS++ patch.

1. **The app's memory resource.** `s_app_uos_res` replaces µOS++'s
   default memory resource at boot. Called from an app's thread, it
   allocates from that app's slot heap. Otherwise it uses the OS heap,
   as before. This covers `new` of µOS++ objects, `os_*_new`, the
   storage of queues and pools, and thread stacks. A block is freed by
   its address, so whatever the app allocates goes away with its slot.
   Two exceptions:
   - when the OS makes an object of its own from an app's thread (the
     second thread of `thread_create`, `exec`), it marks the process
     (`os_alloc_scope`), so the memory comes from the OS heap;
   - if the heap cannot grow (pool and PSRAM heap area full), the allocation falls back to the OS heap.
     That block is lost if the app ends without destroying the object.
2. **Thread wrappers.** `exec` links the app's calls to the thread
   constructors (C++ `thread (...)`, `internal_construct_` for
   `thread_inclusive` and other templates, `os_thread_construct`,
   `os_thread_new`) to OS functions. Each one:
   - takes a stack from the slot heap if the app gives none (on failure
     the app's thread ends with a message, not the OS);
   - enters the thread in the process (`th[2..]`) and binds it to the
     app's TLB space before the thread can run. So `sys_*` calls, VRAM
     and the C++ runtime (per-thread exception state) treat it as the
     app's;
   - builds it as `app_thread`, a `thread` with no added member, whose
     destructor takes it out of the process. A `delete` through the
     vtable therefore also takes it out.

   The destructors `~thread` (D0, D1, D2) are wrapped too, for objects
   of the app's own thread classes.
3. **The end of the app.** In its main thread, after its global
   destructors (or after a fatal error in that thread), the OS kills the
   threads the app left, newest first. A thread's children are newer
   than it, and µOS++ refuses to kill a thread that still has children.
   Each killed thread is unbound and its stack freed. Then the OS
   unlinks every clock-list entry that lies in the app's image (its
   running timers) from `sysclock`, `hrclock` and `rtclock`. It prints
   `[APP] thread 'name' still running at exit: killed`.

**Locks.** The µOS++ allocator calls the memory resource inside
`scheduler::kernel_critical_section`, which is the SMP kernel lock and
can nest. So the slot heaps now use that lock in place of their mutex
(`app_malloc`, `app_free`, the resource). The sections are short: a heap
walk of at most 24 KB.

**Limits.**

- **Thread count.** An app may have `uos_threads_per_proc` µOS++ threads
  at once (`os_config.json`, default 2). Each process uses `2 +
  uos_threads_per_proc` of libtlb_smmu's thread binds, which the build
  sizes to `MAX_PROC_SLOTS × (2 + uos_threads_per_proc)` (64 today; configure
  refuses more than 64). One thread more ends the app's thread with `too many
  µOS++ threads`.
- **The app can break the OS.** Apps run privileged and µOS++ trusts its
  callers. An app that misuses the API can still stop the OS. µOS++
  asserts (and the OS halts) when:
  - a thread exits while it still has live children;
  - a thread is destroyed while its children run;
  - a thread destroys its own object.

  `scheduler::lock`, interrupt masking and the clocks are open to apps.
- **No replacing the OS's resources.** An app cannot replace the OS's
  memory resources: `set_default_resource` and `set_resource_typed<T>`
  return the resource in use and change nothing.
- **Timer callbacks** run in the clock interrupt. They must use only the
  calls µOS++ allows there (post, raise, ...), not `sys_*`.
- **Objects in VRAM** (a timer in a `vmalloc` buffer) are not swept at
  the end.
- **Second thread.** If the second thread (`thread_create`) was started
  from a µOS++ thread, it is that thread's child: it must end first.

**What it costs.** ARM flash +7 KB (the wrappers and the resource); SRAM
+64 B a slot (`th`, `ustack`, `useq` and the exception state of 2 more
threads). The RISC-V root keeps 2 threads a process: no change.

## newlib

- Per process (stdout, `errno`, the `malloc` arena are per process).
  With per-slot libraries, newlib-nano can be a library (`libc-arm.lib`):
  one flash copy per slot, its data in the slot's window. libunix gives
  its system calls: `_write` (the app's tty), `_read`, `_sbrk` (the app's
  heap), `_open` / `_close` / `_lseek` (FAT32).

## Recording µOS++ objects per app: wrappers (chosen; replaced, see above)

As implemented, the OS records no object; see "What the OS does for an
app's µOS++ objects". The thread constructors are still wrapped, so no
µOS++ patch is needed. The comparison below is the one that chose
wrappers over a hook.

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

Today's addresses (`--all` builds).

### SRAM (512 KB at `0x20000000`): the OS's data, the process pool

![SRAM of both roots](figures/mem-sram.svg){width=100%}

The OS's code runs from flash; only `libtlb_smmu`'s hot code is in SRAM.
Step 2 replaced the 4 fixed slots by one pool (`sram_pool_kb_arm`,
`sram_pool_kb_riscv`).

### PSRAM (8 MB; `0x11000000` cached, `0x15000000` uncached)

![PSRAM of both roots](figures/mem-psram.svg){width=100%}

The swap base and size are computed by `cmake/os-config.cmake` and passed
to `libtlb_smmu`'s ports as `TLB_PSRAM_SWAP_OFF` (`kPsramSwapOff` in
`rp2350_uos_smp*.cpp` derives from it; `kPsramSwapBytes` is the rest of
PSRAM). The nominal size string `PSRAM_SWAP_MB_STR` is generated from
`TLB_PSRAM_SWAP_OFF` (no longer hardcoded in `main.cpp`). Option A (done)
moved the swap to 1.5 MB / 6.5 MB, and the apps' heap area to 2.5 MB /
5.5 MB on the ARM root. With `code_arena_kb = 0` (arena off), the swap starts
after `lib_area_kb + psram_heap_kb` on the ARM root (after `lib_area_kb` on
RISC-V). If `code_arena_kb > 0`, the executable code arena, a reserved 4 KB PSRAM staging
block and the 16-byte-per-page `code_page_t` metadata block
(`CODE_ARENA_META_KB`) are inserted after the heap/library area, shifting
`TLB_PSRAM_SWAP_OFF` and reducing nominal swap. CMake derives
`CODE_ARENA_BASE`, `CODE_ARENA_PAGES`, `CODE_ARENA_META_KB`,
`CODE_ARENA_STAGING_BASE` and `CODE_ARENA_DESC_BASE`, and validates
`lib_area_kb + psram_heap_kb + code_arena_kb + CODE_ARENA_META_KB <= 4096`
(also a multiple of 4, 0–4096, and at most 65535 pages).

### Flash (16 MB at `0x10000000`, XIP through the 16 KB cache)

![Flash: the kernel image and the app store](figures/mem-flash.svg){width=100%}

### VRAM (256 MB window at `0x60000000`, trapped, per ASID)

![VRAM and where its pages live](figures/mem-vram.svg){width=100%}

Backed by the SRAM frames, then the PSRAM swap tier, then the SD card.
Code never runs from VRAM.

## Open points

- `os_config.json`: `lib_window_kb` (64), the window base; the swap tier
  follows (option A, agreed and done: swap 7 MB became 6.5 MB;
  `os_config.json` `lib_area_kb`, `psram_heap_kb`, and opt-in
  `code_arena_kb` current 512 (0 disables) with derived `CODE_ARENA_*` /
  `CODE_ARENA_META_KB`; `TLB_PSRAM_SWAP_OFF` and `PSRAM_SWAP_MB_STR` are
  generated by `cmake/os-config.cmake`).
- Code-VMEM-SMMU: optional executable code arena, runtime hooks and the
  `UNIX_CODE_PAGED` native/guest path (`tests/rp2350-unix-mixt/paged/`:
  page-separated `paged.c` and normal libunix `paged_main.c`, Flash-backed
  persistent pages with per-page CRC manifests, SRAM staging, LRU
  eviction/refill, guest `RV_RPC_CODE_FAULT` forwarding and PSRAM `Cache
  Data` globals, cached `code_base` reuse) are described in
  `code-vmem-smmu.md` (status §11); OS-decided dynamic process admission
  (`MAX_PROC_SLOTS = 16`, pool descriptors, runtime library windows,
  decoupled guest tasks; §3.1.3.1) is implemented. General SCL
  arbitrary-layout loading, PSRAM/SD code stores and libraries inside paged
  apps remain future work.
- Order: libraries (and the µOS++ API, newlib) before step 2; step 2 now
  uses dynamic process admission (pool descriptors, runtime library-window
  bitmap, decoupled guest tasks; `code-vmem-smmu.md` §3.1.3.1).
