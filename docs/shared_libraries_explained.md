---
title: "How Shared Libraries Work on RP2350-UnixMixt"
subtitle: "From microSD card discovery and Flash XIP linking to executing many apps with one single library copy via the Software MMU"
date: "27 December 2026"
---

# 1. The Big Picture (Plain English)

**RP2350-UnixMixt** is a compact Unix-like operating system for the Raspberry Pi Pico 2 (Waveshare RP2350-PiZero), running on a dual-core microcontroller that can boot either as **ARM Cortex-M33** or **Hazard3 RISC-V**, and even run opposite-ISA *guest* applications on Core 1.

Unlike a Linux desktop or Raspberry Pi 4, the RP2350 has **no hardware MMU (Memory Management Unit)** for virtual address translation. Instead, the OS combines four hardware resources in a clever split:

- **16 MB QSPI Flash (`0x10000000`) — Execute-in-Place (XIP) for Code:** Both the kernel and all applications/libraries execute directly from Flash through a shared 16 KB XIP cache. Code is never executed from RAM or virtual memory.
- **520 KB SRAM (`0x20000000`) — Fast Working Memory:** Holds the kernel's hot trap handlers, the Flash writer, process stacks/heaps, and the active 4 KB physical page frames of the Software MMU.
- **8 MB PSRAM (`0x11000000`) — Bulk Direct Data & Swap Tier 1:** Holds Software-MMU page tables, cached app globals, per-process library data windows, overflow heaps (ARM root), and the first tier of swap space.
- **microSD Card (FAT32 + Raw Swap Partition) — Permanent Storage & Swap Tier 2:** Holds unlinked `.elf` apps and `.lib` shared libraries as ordinary files, plus a raw swap partition for cold virtual memory pages.

On top of this sits **`libtlb_smmu`**, a **Software MMU** covering a 256 MB virtual address window (`0x60000000`–`0x6FFFFFFF`). The CPU's hardware protection unit (ARM MPU or RISC-V PMP) blocks direct access to that window. Whenever an app reads or writes inside `0x60000000`–`0x6FFFFFFF`, the CPU takes a hardware data fault, and the OS's software trap handler translates the virtual address for the calling process's **Address Space ID (ASID)**, loads the 4 KB page into an SRAM frame (copying from Flash, zero-filling, or swapping in from PSRAM/microSD), emulates the load/store instruction, and resumes the app.

## Why Shared Libraries Are Hard Without a Hardware MMU

Think about a simple C shared library like `shc-arm.lib` (`tests/rp2350-unix-mixt/libs/shared/shc.c`):

```c
static uint32_t s_base = 7u;

uint32_t shc_sum  (uint32_t a, uint32_t b) { return s_base + a + b; }
uint32_t shc_bump (void)                   { return ++s_base; }
uint32_t shc_addr (void)                   { return (uint32_t)(uintptr_t)&s_base; }
```

When compiled as ordinary non-PIC machine code (`-fno-pic`), the instructions of `shc_sum()` and `shc_bump()` bake the **exact numerical address** of `s_base` right into the executable code stored in Flash.

Now suppose **App A (`cb-arm.elf`)** and **App B (`shx-arm.elf`)** are both running at the same time:

1. We want **one single copy** of `shc_sum()` and `shc_bump()` in Flash so we don't waste Flash space or re-link the code for every process.
2. Yet when App B calls `shc_bump()`, `s_base` becomes `8` for App B, while App A **must still see `s_base == 7`**!

On a regular microcontroller with physical addresses only, that is impossible with non-PIC code: if both apps run the same Flash instructions that write to physical address `0x11100210`, App B immediately overwrites App A's `s_base`.

## How RP2350-UnixMixt Solves It

The OS actually supports **three** ways to handle `.lib` files, choosing automatically based on what the library imports and whether it carries a two-line opt-in marker (`.unix_share`):

| Library Flavor | Flash Store Kind | Code Copies | Where Writable Globals Live | Speed vs. Sharing Trade-Off |
|---|---|---|---|---|
| **1. Per-App Callback** | Linked inside `FK_APP` | 1 per app that uses it | App's PSRAM `Cache Data` block | Required when a library calls back into app symbols (e.g., `cbk` → `cb`) |
| **2. Per-Slot Shared Unit** *(default)* | `FK_LIBUNIT` (kind `3`) | 1 per live process slot | Slot's 64 KB direct PSRAM window (`0x11100000+`) | **Fastest** (zero SMMU traps); ideal for `libc`, `printf`, `shp`, `shq` |
| **3. Globally Shared Fixed-VA** *(single copy!)* | `FK_LIBSHARE` (kind `5`) | **1 single copy globally** across all slots and apps | Fixed virtual address (`0x6F001000+`), mapped **Copy-on-Write** per process | **True single-copy sharing** on both ARM and RISC-V with `-fno-pic`; pays ~2.1 µs Soft-MMU trap per global access |

> **The core trick behind single-copy sharing (`FK_LIBSHARE`):** Instead of using complex Position-Independent Code (PIC / GOT / PLT) or reserving CPU registers, the linker bakes a **fixed virtual address inside the Soft-MMU window** (for example `0x6F001000`) into the single Flash copy of the library. Every process executes those exact same Flash instructions natively at full XIP speed—but whenever those instructions touch `0x6F001000`, the Software MMU intercepts the access and redirects **Process A (ASID 1)** and **Process B (ASID 2)** to **two completely separate physical 4 KB SRAM frames**, each lazily seeded from a read-only initial data template kept in Flash.

![End-to-end lifecycle of a single-copy shared library on RP2350-UnixMixt](figures/shlib_guide/01_big_picture.svg){width=100%}

The rest of this guide walks step by step through that entire pipeline—from how a `.lib` file is built on your PC and stored on the microSD card, all the way to multiple apps executing the single Flash copy simultaneously and cleaning up on exit.

**Code:** `os_config.json`, `cmake/os-config.cmake` (Flash/PSRAM/SRAM borders); `tlb_smmu/include/tlb_smmu/posix.h` (`TLB_LIB_FIXED_BASE`, `TLB_MAP_LIB`); `tests/rp2350-unix-lite/main.cpp` (`flash_kind_t`, `proc_slot_t`, `s_procs[]`).

---

# 2. Anatomy of a `.lib` File (Before It Reaches the Board)

On the microSD card (FAT32 Partition 1), applications and libraries sit side by side using a simple naming convention (case-insensitive FAT32 long names up to 63 characters):

- **Apps:** `name-arm.elf` (ARM Cortex-M33) or `name-riscv.elf` (Hazard3 RV32)
- **Libraries:** `name-arm.lib` or `name-riscv.lib`

## Partially Linked Relocatable ELF (`ET_REL`), Not a Linux `.so`

A `.lib` file is **not** a Linux dynamic shared object (`ET_DYN`) with a Global Offset Table (GOT) or Procedure Linkage Table (PLT). Instead, it is a single **relocatable ELF object (`ET_REL`)** produced by compiling the library's C/C++ sources with `-fno-pic` and partially linking them with `-r` (`tests/rp2350-unix-mixt/elf-app.mk`):

- **No `crt0`, no `main()`:** A library is passive code and data called by apps or other libraries.
- **Reachable across the full 32-bit address space:**
  - **ARM** uses `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 -mlong-calls`. `-mlong-calls` forces 32-bit absolute calls (`R_ARM_ABS32`) because Flash (`0x104xxxxx`), SRAM (`0x200xxxxx`), and PSRAM (`0x110xxxxx`) are more than 16 MB apart.
  - **RISC-V** uses `-march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 -mcmodel=medany -mno-relax -msmall-data-limit=0`. `auipc` pairs reach ±2 GB, easily spanning Flash (`0x10xxxxxx`) to Soft-MMU VRAM (`0x6Fxxxxxx`).
- **Merged sections (`app_elf.ld` / `app_elf_eh.ld`):** The linker script collapses C++'s many tiny COMDAT/template sections into a clean handful (`.text`, `.rodata`, `.ARM.extab`, `.ARM.exidx`, `.unix_share`, `.init_array`, `.fini_array`, `.data`, `.bss`) because the embedded loader (`scl::reloc`) accepts at most 64 sections per object.
- **Clean export boundary (`--localize-symbols`):** Each library links in helper archives (`libunix` and `libgcc-app`, minus the unwinder). Right after linking, `objcopy --localize-symbols=loc-<isa>.txt` demotes every symbol from `libunix` and `libgcc` to *local*. Only the library's own functions and globals stay global (`T`/`D`/`B` in `nm`): those are its **exports**. Everything undefined (`U`), such as `__unix_sys` (the OS API table pointer) or functions from another library, is an **import**.

## Opting Into Single-Copy Global Sharing (`.unix_share`)

To tell the OS that a self-contained library should be linked **once globally** as `FK_LIBSHARE` instead of once per slot, the author adds just two lines in any source file of the library (as in `tests/rp2350-unix-mixt/libs/shared/shc.c` and `libs/libcppsh/src/widget.cpp`):

```c
__attribute__ ((section (".unix_share"), used))
static const char shc_share_marker[] = "unix-smmu-share-1";
```

Both linker scripts (`tests/rp2350-unix-lite/apps/app_elf.ld` and `app_elf_eh.ld`) explicitly preserve this section via `KEEP(*(.unix_share))`. No special compiler flags, no PIC flags, no ABI changes, and no manifest files are required.

**Code:** `tests/rp2350-unix-mixt/elf-app.mk`, `tests/rp2350-unix-mixt/libs/Makefile` (compile/strip/`--localize-symbols` rules); `tests/rp2350-unix-lite/apps/app_elf.ld`, `app_elf_eh.ld` (`KEEP(*(.unix_share))`); `tests/rp2350-unix-mixt/libs/shared/shc.c`, `tests/rp2350-unix-mixt/libs/libcppsh/src/widget.cpp` (`.unix_share` markers).

---

# 3. Step 1: Discovery on the microSD Card & Copying to Flash

When you run `exec shx-arm.elf` (or `exec -l alt2-arm.lib alt-arm.elf`) in the shell, the app file does **not** carry a list of library filenames like Linux's `DT_NEEDED`. Instead, the OS discovers every required library purely from **unresolved symbols**.

![Symbol-driven discovery on microSD and copying to the Flash app store](figures/shlib_guide/02_sd_to_flash.svg){width=100%}

Here is the exact sequence executed by Core 0 in `tests/rp2350-unix-lite/main.cpp`:

## 3.1 Fast Path Check First (`cache_lookup`)

Before scanning the microSD card for libraries at all, `proc_spawn_inner()` opens the app file on FAT32 as a streaming `fat_byte_source`, computes its size and IEEE CRC32, and calls `cache_lookup()`. If an already-linked `FK_APP` entry exists in the Flash App Store for this exact app file, OS build ID, `-l` override key, and valid/unchanged libraries (and is not currently running in another process), `exec` skips Steps 1–3 completely and jumps straight to launch (Section 6)!

**Code:** `tests/rp2350-unix-lite/main.cpp` — `proc_spawn()`, `proc_spawn_inner()`, `cache_lookup()`, `cache_start()`; `tests/rp2350-unix-lite/fat32.cpp` — `fat32_file_open()`, `fat32_file_chain()`, `fat32_file_read_at()`.

## 3.2 Scanning the App's Unresolved Symbols (`lib_scan`)

On a cache miss, `cache_build()` calls `lib_scan()`. First, `elf_each_global(app)` walks the app's ELF `.symtab` and counts undefined global symbols that are **not** already provided by the OS or guest supervisor (`lib_os_has(guest, name)`):

- **Native apps** automatically get OS libm (`sinf`, `cosf`, `logf`, `sqrtf`, `log`), `malloc`/`free`/`calloc`/`realloc`, C++ `new`/`delete`/exceptions/RTTI, `__unix_exit`, `__errno`, and the µOS++ API (plus `__register_frame_info`/`__deregister_frame_info` on RISC-V).
- **Guest apps** (opposite ISA on Core 1) get their supervisor's export table (`arm_sup_exports.h` or `rv_sup_exports.h`). Because a guest cannot directly call the other ISA's OS math functions, its math imports automatically pull in `m-arm.lib` or `m-riscv.lib` from the card!

If the app has zero remaining undefined symbols, `lib_scan()` returns immediately without touching any `.lib` files.

**Code:** `tests/rp2350-unix-lite/main.cpp` — `lib_scan()`, `elf_each_global()`, `lib_os_has()`, `guest_sup_resolve()`; `tests/rp2350-unix-mixt/shared/arm_sup_exports.h`, `rv_sup_exports.h`.

## 3.3 Lightweight Hash Scan on the SD Card (`lib_card_syms`)

Next, `lib_scan()` enumerates all `*-arm.lib` (or `*-riscv.lib`) files in the FAT32 root directory using `fat32_list_root()` (no fixed 24-file cap; the list is placed dynamically in the PSRAM workspace). If the user passed `exec -l LIB`, those named libraries are swapped to the front of the list so they win any symbol tie.

Rather than copying every `.lib` file off the slow SD card, `lib_card_syms()` performs a surgical read of each candidate file directly through a `fat_byte_source`:

1. Validates the 52-byte ELF header (`0x7F 'E' 'L' 'F'`, `e_type == ET_REL`, `e_machine == 40` for ARM or `243` for RISC-V).
2. Calls `elf_has_section(f, ".unix_share")` to record whether the library carries a non-empty `.unix_share` marker (`files[i].share`).
3. Reads **only** the global portion of `.symtab` (`first..n`) and `.strtab`, hashing every defined global symbol name into a compact 32-bit `uint32_t` array (`files[i].h[]`).

Because `libc-arm.lib` is 210 KB (and `libc-riscv.lib` is 548 KB), scanning only symbol headers takes milliseconds and copies **zero** unused libraries.

**Code:** `tests/rp2350-unix-lite/main.cpp` — `lib_list_cb()`, `lib_card_syms()`, `elf_has_section()`, `lib_card_syms_free()`; `tests/rp2350-unix-lite/fat32.cpp` — `fat32_list_root()`.

## 3.4 Breadth-First Dependency Closure & Copying to Flash (`libfile_get`)

`lib_scan()` now runs a breadth-first closure starting from the app (`k = -1`) and expanding through each newly adopted library (`k = 0 .. n-1`, up to `kMaxLibs - 1 = 15` libraries per app):

1. For each undefined symbol `sy` (not provided by the OS/supervisor), check if any already-chosen library defines it.
2. Otherwise, check each remaining `.lib` file's precomputed hash array `files[i].h[]` against `sym_hash(sy)`.
3. **Only when a hash matches** does `lib_scan()` call `libfile_get(name, size)` to obtain a Flash XIP pointer (`const uint8_t*`) to that `.lib` file!
4. Inside `libfile_get()`:
   - Computes the file's `(size, CRC32)` directly from the SD card (`file_key()`, streaming 512 bytes at a time).
   - Searches the Flash App Store directory for an existing `FK_LIBFILE` entry matching `(name_hash, name, size, CRC32)`. Note that `FK_LIBFILE` has `key_build = 0`—it does **not** depend on the OS build, so raw `.lib` copies survive kernel reflashes!
   - **On a hit:** Pins the extent in `s_pin[]` so eviction cannot touch it during this `exec`, and immediately returns the direct Flash XIP address `0x10400000 + extent + data_off`.
   - **On a miss (first use or modified file on SD):**
     - Allocates a 4 KB-aligned Flash extent (`extent_alloc()`).
     - Opens a Flash transaction (`flash_txn_begin()`), reads the file from FAT32 in 512-byte chunks (`fat32_read_chunks()`), buffers into a 4 KB SRAM sector, and writes each full sector to Flash (`flash_write_bytes()`).
     - Writes Sector 0 (`flash_obj_hdr`, `kind = FK_LIBFILE`) and ends the transaction.
     - Re-verifies `crc32_ieee()` straight from the Flash XIP pointer against the card's CRC32.
     - Commits the new directory entry (`dir_add()`), atomically dropping any stale older copy of the same `.lib` in the same directory write, and prints:
       ```text
       copying shc-arm.lib to the app store (4 KB)
       ```
5. Finally, `elf_defines()` confirms the exact symbol string in the Flash XIP copy (eliminating any hash collision) and adds the library to the app's closure, recording directed dependency edges `s->dep[k][j] = true`.

From this moment onward, the linker reads the `.lib` directly from Flash XIP via `loader::memory_byte_source`—consuming **zero RAM** to hold the raw `.lib` file!

**Code:** `tests/rp2350-unix-lite/main.cpp` — `libfile_get()`, `elf_defines()`, `pin_extent()`, `extent_alloc()`, `dir_add()`; `tests/rp2350-unix-lite/fat32.cpp` — `fat32_read_chunks()`.

---

# 4. Step 2: Dependency Graph, Cycles & Classification

Once `lib_scan()` knows the exact set of libraries an app needs and the directed import graph `dep[q][d]` ("library `q` imports a symbol defined by library `d`"), it must decide **how each library can safely be shared**.

![Dependency graph, cycle grouping, and three-way library classification](figures/shlib_guide/03_classification_graph.svg){width=100%}

## 4.1 Detecting App Callbacks (Transitive Closure)

First, for every library `q`, `lib_scan()` checks whether `q` has an undefined symbol that neither the OS nor any library defines, but **the app itself defines** (`s->app_dep[q] = true`). A real example in the test suite is `cbk-arm.lib`, which imports `app_cb()` and `app_tag` directly from `cb-arm.elf`.

Next, `lib_scan()` computes the full reachability matrix `s->reach[q][d]` using Floyd–Warshall transitive closure. Any library `q` where `app_dep[q]` is true—*or* which can reach any library `d` with `app_dep[d]`—is marked **per-app** (`s->shared[q] = false`). Why? Because its machine code must embed the exact addresses of that specific app's functions/variables; it cannot be shared with a different app. All remaining libraries have `s->shared[q] = true`.

## 4.2 Collapsing Mutual Cycles Into Atomic Units

Sometimes libraries import from each other in a cycle—for instance the test fixture `c1 → c2 → cpp3 → c2`. Neither library can be linked before the other.

Using the reachability matrix, `lib_scan()` groups mutually reachable libraries (`reach[q][p] && reach[p][q]`, i.e., strongly connected components) into a single **unit** (`s->unit[q]`). A library with no cycle is simply a unit of 1. The OS then topologically sorts all units into `s->uorder[]` so every unit appears **after** the units it imports from.

## 4.3 Deciding Per-Slot (`FK_LIBUNIT`) vs. Single-Copy Global (`FK_LIBSHARE`)

Finally, `lib_scan()` determines which shared units qualify for the globally shared single-copy fixed-VA path (`s->unit_share[u]`):

1. **All members marked & shared:** Every library `q` in unit `u` must have `s->shared[q] == true` AND `s->share[q] == true` (non-empty `.unix_share` section).
2. **Transitive purity (fixed-point propagation):** If a marked unit `u` imports from another unit `v` whose `unit_share[v]` is `false` (a legacy per-slot unit), then `unit_share[u]` is automatically **downgraded to `false`**. Why? Because symbols imported from a per-slot unit have slot-specific PSRAM/Flash addresses, so the dependent unit's code cannot be slot-independent either.

The result is a clean, completely automatic three-way partition:

- **Per-App (`!shared[q]`):** e.g., `cbk` — linked together with the app inside `FK_APP`.
- **Per-Slot Shared (`shared[q] && !unit_share[u]`):** e.g., `shp`, `shq`, `libc`, `c1/c2/cpp3` — linked once per slot as `FK_LIBUNIT` with fast direct PSRAM globals.
- **Single-Copy Global (`shared[q] && unit_share[u]`):** e.g., `shc`, `cppsh` — linked **once globally** as `FK_LIBSHARE` with fixed virtual data addresses in `0x6F001000+`!

**Code:** `tests/rp2350-unix-lite/main.cpp` — `lib_scan()` (populates `s->dep[][]`, `s->reach[][]`, `s->app_dep[]`, `s->shared[]`, `s->unit[]`, `s->uorder[]`, `s->unit_share[]`).

---

# 5. Step 3: Streamed Linking Into Flash (`unit_get` & `cache_build`)

With the dependency graph sorted, `cache_build()` walks `s.uorder[]` in dependency order and calls `unit_get()` for each shared unit, then links the app (plus any per-app callback libraries) last.

![Streamed linking pipeline and Flash extent anatomy for FK_LIBSHARE](figures/shlib_guide/04_flash_extent_and_stream.svg){width=100%}

## 5.1 Checking for an Existing Linked Unit

Inside `unit_get()`, the OS builds a cryptographic-strength cache key `kcrc` (CRC32) over:

- Every member `.lib` file's `(name_hash, size, crc32)`,
- Every imported dependency unit's `(extent, generation)`,
- And either the magic tag `"SHAR"` (`0x53484152`, `slot = 0`) for `FK_LIBSHARE`, or the numeric `slot` (`reserved[0] = slot + 1`) for `FK_LIBUNIT`, combined with `e_machine` (ISA) and `g_build_id` (FNV-1a hash of the OS/supervisor export tables).

If a matching `FK_LIBSHARE` entry already exists in the Flash App Store directory—even if it was linked by a completely different app earlier, or before a reboot—`unit_get()` returns its Flash reference immediately! **Zero linking, zero Flash writes.**

## 5.2 Streamed Split-Area Linking (SCL Patch 0007)

If the unit is missing (first time ever, or after a `.lib` file / dependency / OS update), `unit_get()` links it directly into Flash using **SCL Patch 0007** (`measure_split_set_no_init` + `load_split_set_stream_no_init`). This avoids staging a huge code buffer in RAM:

1. **Pass 1 — Exact Measure (`measure_split_set_no_init`):** Reads the raw `FK_LIBFILE` ELF(s) directly via Flash XIP and computes exact `layout.code_bytes`, `layout.data_bytes`, and `layout.exidx_entries` without copying a single section.
2. **Allocate Addresses:**
   - **Fixed Virtual Data Address (for `FK_LIBSHARE`):** Rounds `data_bytes` up to a 4 KB page multiple (`share_bytes`, minimum 4 KB) and calls `share_va_alloc(share_bytes, &share_va)`. This scans all live `FK_LIBSHARE` directory entries and picks the lowest non-overlapping page-aligned range starting at `kShareVaBase = 0x6F001000` (inside the 15 MB fixed window `0x6F000000`–`0x6FEFFFFF`; page `0x6F000000` is reserved for `__unix_sys`).
   - *(For legacy `FK_LIBUNIT`, `win_alloc(slot, data_b, &woff)` allocates a first-fit range after the 528-byte `lib_hdr_t` inside the slot's 64 KB PSRAM window.)*
   - **Flash Extent (`extent_alloc`):** Computes the total sector-aligned extent size needed for:
     - Sector 0 (`0x0000`): `flash_obj_hdr` (4 KB)
     - Code sectors (`0x1000`): relocated `.text` + `.rodata` + sorted `.ARM.exidx`
     - Export table sectors (sector-aligned after code): `{hash, resolved_addr, name_off} × N` + NUL-terminated names
     - Data template sectors (sector-aligned after exports): for `FK_LIBSHARE`, the full page-aligned, zero-padded initial data image (`share_bytes`)
3. **Pass 2 — Streamed Relocation (`load_split_set_stream_no_init`):**
   - **Code run address:** `run = 0x10400000 + extent + 0x1000` (its permanent Flash XIP address!).
   - **Data run address:** `data_run = share_va` (e.g., `0x6F001000` for `FK_LIBSHARE`), staged transiently in a zeroed RAM buffer `dbuf` (the 64 KB library window if it fits, or a temporary PSRAM/SRAM `tmp_mem` block for larger data).
   - **Symbol Resolution (`link_resolve`, with SCL patch 0006 `ext_first = true`):** Every unresolved symbol is resolved in strict priority order:
     1. `__unix_sys` → **`0x6F000000` (`kShareSysVa`)** for `FK_LIBSHARE` (or `&whdr->sys` in PSRAM for `FK_LIBUNIT`).
     2. OS / guest supervisor exports (`os_resolve`).
     3. Previously linked dependency units' **Flash XIP export tables** (`unit_export_find`).
     4. Other modules inside the current group (for cycles; or per-app libs with the app last).
   - As SCL relocates code sections in ascending run-address order (carrying an 8-byte overlap window across chunk boundaries for split Thumb/RISC-V instructions and sorting `.ARM.exidx` entries into an auxiliary buffer), it feeds a **4 KB `flash_code_sink`**. Each time 4 KB fills, `flash_write_bytes()` erases and programs one Flash sector.
4. **Streamed Export Table & Data Template:**
   - Immediately after the code sectors, `unit_get()` streams the unit's export table (`{sym_hash, resolved_addr, name_off}` followed by symbol strings) through the same 4 KB sink—zero full RAM copy needed. Notice that for an `FK_LIBSHARE` unit, exported function addresses point to **Flash XIP (`0x104xxxxx`)** and exported data addresses point to **fixed VRAM VAs (`0x6F001xxx`)**.
   - Sector 0 (`flash_obj_hdr`) is written with `share_va`, `share_bytes`, constructor/finalizer arrays (`libs[]`, stored as **absolute fixed VAs** for `FK_LIBSHARE`), and `exidx` metadata.
   - The relocated, zero-padded `dbuf` (containing `.data`, zeroed `.bss`, `.init_array`, `.fini_array`, C++ vtables/typeinfo) is written into the template sectors at `extent + data_off`.
5. **Atomic Power-Cut-Safe Commit (`dir_add`):**
   - Only after every code, export, header, and template sector is safely in Flash does the OS write the **alternate 16 KB directory copy** (its superblock—carrying CRC32s of all 4 directory sectors—written dead last). A power cut at any earlier byte simply leaves the extent unreferenced and invisible at next boot!
   - The shell logs:
     ```text
     linking shc-arm.lib as a shared fixed-VA library in flash (1 KB code, 4 B data at 0x6f001000)
     ```
   - Any older stale copy of the unit (and apps linked against that old copy) is dropped atomically via `store_drop_cascade()`.

**Code:** `tests/rp2350-unix-lite/main.cpp` — `unit_get()`, `share_va_alloc()`, `win_alloc()`, `link_resolve()`, `unit_export_find()`, `flash_code_sink_write()`, `dir_add()`, `store_drop_cascade()`; `patches/SCL-shared-new/0006-reloc-load_split_set_no_init-ext_first-*.patch` & `0007-reloc-streamed-split-set.patch` (`measure_split_set_no_init()`, `load_split_set_stream_no_init()`).

## 5.3 How Flash Writes Stay Safe While Running XIP & PSRAM

Because QSPI Flash (CS0) and PSRAM (CS1) share one QMI controller and one 16 KB XIP cache on the RP2350, **neither core may read Flash or PSRAM** during an erase or page program. `flash_rp2350.cpp` handles this cleanly per 4 KB sector:

1. `flash_txn_begin()` acquires the Flash and loader locks and borrows a 4 KB SRAM staging buffer (since PSRAM is offline during the write).
2. **Core 1 is parked in SRAM** only for the duration of one 4 KB sector write (up to ~81 ms on the Puya QSPI chip):
   - If Core 1 runs native µOS++, `cpu_online(1, false)` takes it out of scheduling and its SRAM idle loop spins on `g_flash_park_req` with interrupts masked.
   - If Core 1 runs a guest supervisor (`rv_sup`/`arm_sup`, already resident in SRAM), `sup_halt_req` pauses it safely between instructions/RPCs.
3. Core 0 masks interrupts, cleans dirty PSRAM lines from the XIP cache (`xip_cache_clean_all`), saves QSPI pad and QMI CS0/CS1 registers, invokes the boot ROM (`connect_internal_flash`, `flash_exit_xip`, erase + 16 × 256 B page program, `flash_flush_cache`), restores XIP + PSRAM QMI registers, re-enables interrupts, and resumes Core 1!

**Code:** `tlb_smmu/src/ports/flash_rp2350.cpp` — `mu_flash_run()`, `mu_flash_cmd()`; `tlb_smmu/src/ports/rp2350_uos_smp.cpp` & `rp2350_uos_smp_rv.cpp` — `tlb_uos_core1_park_request()`; `tests/rp2350-unix-lite/main.cpp` — `flash_txn_begin()`, `flash_write_bytes()`, `flash_txn_end()`.

## 5.4 Linking the App Itself (`cache_build`)

After all shared units are ready, `cache_build()` links the app together with any per-app callback libraries (`!shared[q]`, app last) using the same streamed pipeline:

- Code streams into a new `FK_APP` Flash extent.
- The app's own globals (`.data`/`.bss`) go into a dedicated block in PSRAM's **Cache Data** region (`0x110C0000`–`0x110FFFFF`).
- **Crucial global-cache bonus:** Look at `bound` in `cache_build()` (line 6521 of `main.cpp`): if every shared unit the app uses is `FK_LIBSHARE` (no per-slot `FK_LIBUNIT`), then `bound == false`! The app's `FK_APP` entry is stored with **`slot = 0` (global, unbound to any slot)**, and its `lib_hdr_t` is placed at offset 0 of its own PSRAM globals block. That means even the linked app can run from *any* free process slot without relinking!

**Code:** `tests/rp2350-unix-lite/main.cpp` — `cache_build()`, `app_link_stream()`, `module_rt()`, `proc_lib_window_ensure()`.

---

# 6. Step 4: Executing Many Apps With One Single Library Copy

Now comes the payoff. Suppose **Process A (`cb-arm.elf`)** and **Process B (`shx-arm.elf`)** are spawned **concurrently**. Both call functions in `shc-arm.lib`, which exists as **one single `FK_LIBSHARE` extent in Flash** (with `share_va = 0x6F001000`, `share_bytes = 4096`).

![How two concurrent apps execute one single Flash library copy with isolated private data](figures/shlib_guide/05_single_copy_multi_app.svg){width=100%}

Let's trace every exact step from `exec` to isolated execution!

## 6.1 Step-by-Step Launch (`cache_setup` → `proc_launch` → `share_map_process`)

For **each** process (Process A and Process B independently):

1. **Record unit references & runtime metadata (`cache_setup`):**
   - Walks the app's `h.units[]` list. For each `FK_LIBSHARE` unit:
     - Appends `{extent, generation}` to `p->shares[p->nshares++]`. While `p->shares[]` contains that extent, `share_busy(extent)` returns `true`—guaranteeing that eviction and `lib rm` **cannot delete or overwrite** the shared Flash copy while any process uses it!
     - Copies the unit's constructor/destructor array addresses (fixed VAs inside `0x6F001000+`) into `p->lib_hdr->rt[]`.
     - Copies the unit's `.ARM.exidx` table range into `p->lib_hdr->x[]` and increments its reference count in `s_share_exidx[]` (`share_exidx_ref()`), so the ARM unwinder registers the shared code range only once regardless of how many processes use it.
   - **Zero bytes of `FK_LIBSHARE` data are copied yet!** (Contrast with per-slot `FK_LIBUNIT`, which `memcpy`s its initial globals into the PSRAM window right here.)

2. **Create a private Soft-MMU Address Space (`tlb_space_init`):**
   - `proc_launch()` calls `tlb_space_init(&p->space, p->name)`, assigning a unique 16-bit **ASID** (e.g., Process A gets `ASID = 1`, Process B gets `ASID = 2`).
   - Because `tlb_space_t` allocates its L1 page table and VMA table lazily in PSRAM, creating the space costs only 16 bytes of SRAM.

3. **Map the Fixed Library Data VAs Copy-on-Write (`share_map_process`):**
   - Immediately after `tlb_space_init()` and before the app's thread or Core 1 guest starts, `proc_launch()` calls `share_map_process(p, is_guest_app)`:
   - For each `FK_LIBSHARE` unit in `p->shares[]`, it installs a **lazy private Copy-on-Write VMA** in `p->space`:
     ```c
     tlb_mmap_in (&p->space,
                  (void*)(uintptr_t)h.share_va,         /* e.g. 0x6F001000 */
                  h.share_bytes,                        /* e.g. 4096 bytes */
                  TLB_PROT_RW,
                  TLB_MAP_FIXED | TLB_MAP_PRIVATE | TLB_MAP_DIRECT | TLB_MAP_LIB,
                  (const void*)(kAppStoreBase + e.extent + h.data_off), /* Flash template */
                  0u);
     ```
     - `TLB_MAP_FIXED` pins it to the exact virtual address baked into the Flash code (`0x6F001000`).
     - `TLB_MAP_DIRECT` points directly at the read-only initial data template in Flash (`0x104xxxxx`)—still **zero bytes copied at launch**!
     - `TLB_MAP_PRIVATE` tells `libtlb_smmu` that writes must never modify the source or leak across ASIDs.
     - `TLB_MAP_LIB` is a kernel-only authorization flag: `tlb_vma.c` actively **blocks** ordinary app `mmap()` calls from touching or aliasing `0x6F000000`–`0x6FEFFFFF` unless `TLB_MAP_LIB` is set!

4. **Map and Patch the Per-Process `__unix_sys` Page (`0x6F000000`):**
   - Shared library code also calls OS/libunix services (`printf`, `malloc`, etc.) through the `__unix_sys` pointer—which for `FK_LIBSHARE` was linked to the fixed VA **`0x6F000000`** (`kShareSysVa`).
   - `share_map_process()` maps page `0x6F000000` as private anonymous memory (`TLB_MAP_FIXED | TLB_MAP_PRIVATE | TLB_MAP_ANON | TLB_MAP_LIB`) and immediately writes that process's API table pointer using `tlb_write(&p->space, 0x6F000000, &sys, 4)`:
     - For a **native app:** `&g_unix_api` (the OS API table).
     - For a **Core 1 guest:** `guest_sup_word(GUEST_SUP_API_PTR)` (`&g_rv_api` or `&g_arm_api`).
   - Thus, the exact same single Flash code can serve native processes *and* guest processes with different API tables simultaneously!

**Code:** `tests/rp2350-unix-lite/main.cpp` — `cache_setup()`, `proc_launch()`, `share_map_process()`, `share_ref_header()`, `guest_sup_word()`; `tlb_smmu/src/tlb_core.c` — `tlb_space_init()`, `tlb_write()`; `tlb_smmu/src/tlb_vma.c` — `tlb_mmap_in()`, `find_free_va_l()`.

## 6.2 Inside the Soft-MMU: What Happens on Read, Write, and CoW Break

Now both processes are running. Watch what happens instruction by instruction inside `tlb_smmu/src/tlb_core.c`:

![Inside the Soft-MMU: hardware trap, ASID Soft-TLB, demand paging, and Copy-on-Write break](figures/shlib_guide/06_soft_mmu_trap_cow.svg){width=100%}

### 1. Instruction Fetch — Full Speed, Zero Traps
When Process A calls `shc_sum(1, 2)` and Process B calls `shc_bump()`, both CPUs jump straight to the **exact same Flash XIP address** (`0x104xxxxx`). Instruction fetches and `.rodata` constant reads hit QSPI Flash directly through the 16 KB XIP cache. No fault, no Soft-MMU overhead, no duplication.

### 2. Process A Reads `s_base` at `0x6F001000` (First Touch, Read-Only CoW)
Inside `shc_sum()`, the CPU executes a load (`ldr r3, [r2]` on ARM or `lw a5, 0(a5)` on RISC-V) from `0x6F001000`:

1. **Hardware Fault:** The ARM MPU (`AP=00, XN=1`) or RISC-V PMP triggers a data-access fault (MemManage / `mcause=5`).
2. **Soft-TLB Check (`tlb_touch_l`):** Checks the core's 32-entry 2-way Soft-TLB for `(ASID=1, VPN=0x0F001)`. First access → miss.
3. **Lazy VMA → L2 → PTE Materialization:** Walks Process A's private `tlb_space_t`, finds the `TLB_SRC_DIRECT` VMA at `0x6F001000`, allocates a 2 KB L2 table in PSRAM on demand, and creates the PTE with:
   ```text
   flags    = TLB_PTE_VALID | TLB_PTE_READ | TLB_PTE_WRITE | TLB_PTE_COW
   src_kind = TLB_SRC_DIRECT
   ```
4. **Page-In from Flash Template:** `frame_alloc_l()` grabs a free 4 KB SRAM frame (say Frame `F14`) from the shared SRAM arena and executes `memcpy(F14, flash_template_ptr, 4096)`. Frame `F14` now holds `s_base = 7`.
5. **Hold Back Write Permission in Soft-TLB:** Notice `effective_tlb_prot()` in `tlb_core.c` (lines 774–775): while `TLB_PTE_COW` is set, the Soft-TLB entry is inserted with **`TLB_PROT_READ` only**! That guarantees a later write will intentionally miss the fast permission check and break CoW cleanly.
6. **Instruction Emulation:** `tlb_emulate.c` (or `tlb_emulate_rv.c`) decodes the faulting load instruction, reads `7` from Frame `F14`, writes `7` into the destination CPU register, advances the PC, and returns from the fault. Process A computes `7 + 1 + 2 = 10`!

### 3. Process B Writes `s_base` at `0x6F001000` (Copy-on-Write Break!)
Meanwhile, Process B calls `shc_bump()`, which executes a load-increment-store at the **exact same virtual address `0x6F001000`**:

1. Because Process B has **`ASID = 2`**, its Soft-TLB lookup `(ASID=2, VPN=0x0F001)` never matches Process A's entry!
2. Process B's own `tlb_space_t` materializes its **own** PTE and allocates a **separate** 4 KB SRAM frame (say Frame `F21`), copying the untouched Flash template (`s_base = 7`) into Frame `F21`.
3. When `shc_bump()` executes the store (`str` / `sw`) of `8` to `0x6F001000`, `tlb_touch_l(..., write=true)` sees `TLB_PTE_COW` set and triggers the **CoW break**:
   - Clears `TLB_PTE_COW`,
   - Changes `pte->src_kind` from `TLB_SRC_DIRECT` to `TLB_SRC_ANON`,
   - Sets `TLB_PTE_DIRTY`,
   - Refills the Soft-TLB with **`TLB_PROT_READ | TLB_PROT_WRITE`**,
   - Emulates the store into Frame `F21` (`s_base` becomes `8`).
4. **Result:**
   - Process A reads `0x6F001000` → hits Soft-TLB `(ASID=1)` → Frame `F14` → **`7`**!
   - Process B reads `0x6F001000` → hits Soft-TLB `(ASID=2)` → Frame `F21` → **`8`**!
   - Flash template → **still `7`**, untouched, ready for Process C, D, E...
   - If SRAM frames later run low, Process A's clean `TLB_SRC_DIRECT` Frame `F14` is simply dropped (zero swap write—re-copied from Flash if needed again), while Process B's dirty `TLB_SRC_ANON` Frame `F21` is smoothly evicted to PSRAM Swap Tier 1 (or microSD Swap Tier 2) and paged back on its next access!

**Code:** `tlb_smmu/src/tlb_mpu.c` & `tlb_pmp_rv.c` (`tlb_mpu_install()`); `tlb_smmu/src/tlb_core.c` — `tlb_touch_l()`, `tlb_lookup_l()`, `tlb_insert_l()`, `frame_alloc_l()`, `tlb_prepare_l()`; `tlb_smmu/src/tlb_emulate.c` (`tlb_fault_dispatch()`, `tlb_emulate_l()`); `tlb_smmu/src/tlb_emulate_rv.c` (`riscv_trap_exception_hook()`).

---

# 7. Constructors, Destructors, C++ Exceptions & Cross-ISA Guests

Real C and C++ libraries do more than hold integers—they run global constructors (`cppsh` in `libs/libcppsh/src/widget.cpp`), use virtual tables and `new`/`delete`, throw C++ exceptions across library boundaries (`cppeh`/`ehx`), and run on **Core 1 opposite-ISA guests**. Here is how the OS keeps all of that working seamlessly:

## 7.1 Constructor & Destructor Ordering

During `unit_get()` and `cache_build()`, `lib_ctor_order()` sorts libraries depth-first (dependencies before dependents) and records each library's `.init_array` and `.fini_array` into `lib_hdr_t` (`p->lib_hdr`):

1. **Before `main()`:** Shared units' `.init_array` functions run first (in dependency order), then per-app libraries' `.init_array`, then the app's own `.init_array` (`elf_run_init()`).
2. **At exit (`return` or `__unix_exit`):** The app's `atexit()` handlers run in LIFO order, then the app's `.fini_array` in reverse, then the libraries' `.fini_array` in reverse!
3. For an `FK_LIBSHARE` library, its `.init_array` and `.fini_array` live inside its fixed-VA data window (`0x6F001000+`). Reading those function pointers during startup/teardown goes cleanly through the process's Soft-MMU mapping—and the constructor functions themselves execute natively in Flash XIP while initializing the process's private CoW globals!

## 7.2 Cross-Library C++ Exceptions

- **ARM Cortex-M33:** Uses sorted `.ARM.exidx` tables stored at the end of each Flash extent's code section. For `FK_LIBSHARE`, `share_exidx_ref()` / `share_exidx_unref()` reference-count each shared code range in `s_share_exidx[]` so multiple concurrent processes share a single unwinder registration (and `arm_sup` reads `lib_hdr_t::x[]` for ARM guests on Core 1).
- **RISC-V Hazard3:** Uses DWARF `.eh_frame` tables. Each exception-enabled library links `crtbegin-rv.o` / `crtend-rv.o` with `-T apps/app_elf_eh.ld`. Its constructor calls `__register_frame_info()` at startup; the OS (and `rv_sup`) track each process's registered frames in a dynamic list so even if an app crashes or is killed (`kill -9`), stale frame records are deregistered cleanly before memory is reused.

## 7.3 Core 1 Opposite-ISA Guests (`rv_sup` & `arm_sup`)

On an ARM root, a RISC-V app (`shx-riscv.elf`) runs natively on Core 1 (switched into Hazard3 mode) under `rv_sup`; on a RISC-V root, an ARM app (`shx-arm.elf`) runs on Core 1 (switched into Cortex-M33 mode) under `arm_sup`.

How does a guest use a single-copy `FK_LIBSHARE` library?

1. **Code execution:** Core 1 fetches the RISC-V (or ARM) `FK_LIBSHARE` code directly from Flash XIP through the shared XIP cache—identical to native!
2. **Data accesses (`0x6Fxxxxxx`):** Core 1's PMP/MPU traps the load or store in `rv_sup` / `arm_sup`. The supervisor decodes the faulting instruction and sends a synchronous **`RV_RPC_VMEM_READ` / `RV_RPC_VMEM_WRITE`** request over the 1 KB shared SRAM mailbox (`0x2007F000`, `guest_bridge.h`) to the Core 0 proxy thread.
3. **Core 0 emulation:** Core 0 calls `tlb_space_access(&p->space, ...)` using the guest process's exact `tlb_space_t` (ASID), performing the exact same Soft-TLB lookup, Flash template page-in, and CoW break, and returns the value via the mailbox!
4. **Per-process `__unix_sys`:** Because `share_map_process()` already patched page `0x6F000000` with `guest_sup_word(GUEST_SUP_API_PTR)`, when the shared library invokes `printf()` or `malloc()` via `__unix_sys`, it calls straight into the guest supervisor's API table (`&g_rv_api` / `&g_arm_api`).

**Code:** `tests/rp2350-unix-lite/main.cpp` — `lib_ctor_order()`, `elf_run_init()`, `elf_run_fini()`, `share_exidx_ref()`, `share_exidx_unref()`, `guest_proxy_func()`; `tests/rp2350-unix-mixt/shared/guest_bridge.h` (`lib_hdr_t`, `rv_bridge_t`); `tests/rp2350-unix-lite/rv_sup/rv_sup.c` (`rv_trap_handler()`, `rv_rpc()`); `tests/rp2350-unix-mixt/arm_sup/arm_sup.c` (`arm_fault_handler()`, `arm_rpc()`).

---

# 8. Complete Memory Map, Caching, Pinning & Teardown

Putting all four memory spaces together reveals how cleanly every piece fits inside the RP2350's hardware limits:

![Complete RP2350-UnixMixt four-tier memory architecture for shared libraries](figures/shlib_guide/07_memory_map_complete.svg){width=100%}

## 8.1 Cache Hits Across Reboots

Because the 12 MB Flash App Store (`0x10400000`–`0x10FFFFFF`) sits above the ~2.4 MB kernel image and survives both reboots and `openocd program` flashes:

- On every subsequent `exec shx-arm.elf` (even after a full power cycle), `cache_lookup()` finds the `FK_APP` entry (`slot = 0`), verifies the SD card CRCs of the app and its `FK_LIBSHARE` unit's `.lib` file, and launches **immediately**—with zero SD copying, zero relinking, and zero Flash writes!
- If you overwrite `shc-arm.lib` on the microSD card with a new build, the next `exec` sees a CRC32 mismatch: it automatically copies the new `FK_LIBFILE`, relinks `FK_LIBSHARE` once, cascades stale dependents, and runs the updated code.

## 8.2 Pinning, Safety & Eviction Policy

The Flash App Store has 255 usable directory slots and 12 MB of extent space. To prevent live processes from ever having code or templates pulled out from under them:

- **During `exec` linking:** Every `FK_LIBFILE`, `FK_LIBUNIT`, and `FK_LIBSHARE` extent touched by the current `exec` is pinned in `s_pin[]` (`unit_pinned()`).
- **While processes run:**
  - `slot_busy()` protects any `FK_LIBUNIT` or slot-bound `FK_APP` whose slot is active.
  - `share_busy(extent)` scans all active `s_procs[]` descriptors' `shares[]` arrays, refusing to evict or `lib rm` any `FK_LIBSHARE` extent currently mapped by **any** live process!
  - `extent_running()` protects every running `FK_APP` extent.
- **Eviction order when the store is full:** Oldest idle entries first, strictly in order:
  1. Cached apps (`FK_APP`),
  2. Raw library file copies (`FK_LIBFILE`),
  3. Linked library units (`FK_LIBUNIT` / `FK_LIBSHARE`), using `store_drop_cascade()` to atomically drop the unit *and* every unit/app linked against it in a single power-cut-safe directory commit.

## 8.3 Clean Process Exit & Teardown

When Process B (`shx-arm.elf`) exits or is killed:

1. Destructors run (app `atexit` + `.fini_array`, then libraries' `.fini_array` in reverse).
2. `tlb_space_destroy(&p->space)` walks Process B's page tables, releases every private SRAM frame (e.g., Frame `F19` and Frame `F21`), frees any PSRAM/microSD swap slots used by evicted dirty library pages, returns its L1/L2/VMA tables to PSRAM, and flushes `ASID = 2` from both cores' Soft-TLBs.
3. `elf_release(p)` calls `share_unref_all(p)`, decrementing ARM `.ARM.exidx` refcounts and clearing `p->shares[]` (dropping `p->nshares = 0`).
4. Process B's SRAM pool blocks (descriptor, stack, heap) and any allocated PSRAM library window return to their pools.
5. **The single `FK_LIBSHARE` Flash extent stays intact and ready:** Process A continues running uninterrupted on Frame `F14`, and the next app that needs `shc-arm.lib` immediately reuses the exact same Flash copy!

**Code:** `tests/rp2350-unix-lite/main.cpp` — `cache_lookup()`, `share_busy()`, `slot_busy()`, `extent_running()`, `cache_evict_one()`, `libfile_evict_one()`, `unit_evict_one()`, `store_drop_cascade()`, `elf_release()`, `share_unref_all()`; `tlb_smmu/src/tlb_core.c` — `tlb_space_destroy()`.

---

# 9. Trade-Offs, Performance & Practical Usage

Why does RP2350-UnixMixt keep **both** per-slot units (`FK_LIBUNIT`) and single-copy fixed-VA units (`FK_LIBSHARE`)—and why did it *not* adopt traditional `-fPIC` / GOT / PLT?

## 9.1 Architectural Comparison

| Property | Per-Slot Unit (`FK_LIBUNIT`, default) | Single-Copy Fixed-VA (`FK_LIBSHARE`, `.unix_share`) | Per-App Callback (in `FK_APP`) | Hypothetical PIC / GOT (`-fPIC`) |
|---|---|---|---|---|
| **Flash code copies** | 1 per live slot (up to 16) | **1 single copy globally** | 1 per app | 1 globally (ARM only; broken on stock RV32) |
| **Per-process data isolation** | Direct 64 KB PSRAM window per slot | **Per-ASID CoW 4 KB pages at fixed VA** | App's PSRAM `Cache Data` block | Reserved base register (`r10`) + per-slot GOT |
| **Toolchain / ABI impact** | None (`-fno-pic`, both ISAs) | **None (`-fno-pic`, both ISAs)** | None | Must reserve register & rebuild OS/newlib/libgcc |
| **Code & `.rodata` speed** | Full Flash XIP speed | **Full Flash XIP speed** | Full Flash XIP speed | Full XIP + extra GOT indirection |
| **Global variable access speed** | Direct PSRAM (~ns; **zero traps**) | **~2.12 µs native Soft-TLB hit** (+ page-in/swap; guest adds mailbox RPC) | Direct PSRAM (zero traps) | Extra GOT load + direct PSRAM |
| **Supports app callbacks?** | No | No (auto-downgraded) | **Yes** (e.g., `cbk` → `cb`) | Only with per-slot GOT patching |
| **Supports C++ vtables/RTTI/EH?** | Yes | Yes (`cppsh` verified) | Yes | Complex canonical metadata issues |
| **Best suited for** | **`libc`, `m`, `printf`, hot C++ state** | **Cold / state-light shared libs (`shc`, `cppsh`, plugins, codecs)** | Tightly coupled app callbacks | Not adopted (high ABI/RISC-V cost) |

## 9.2 Key Measured Costs

From the board benchmarks documented in `docs/ABSTRACT.md`, `PIC.md`, and `docs/psram_flash_apps_design.md`:

- **Code, branches, local stack variables, and `.rodata` constants:** Full native speed (Flash XIP / SRAM stack, **0 traps**).
- **Native Soft-TLB hit on a `0x6Fxxxxxx` global:** **~2.12 µs** per load/store.
- **Soft-TLB miss (PSRAM L1/L2 page walk):** **~4 µs**.
- **PSRAM swap tier 1 page-out / page-in (4 KB):** **~71 µs write / ~89 µs read** (microSD tier 2: milliseconds).
- **One-time Flash write on cache miss (4 KB sector erase + 16 × 256 B program):** **up to ~81 ms** (Core 1 parked per sector). Cache hits perform **zero** Flash writes.

> **Rule of thumb:** Mark a library with `.unix_share` when it is **self-contained** (no app callbacks), **used across many concurrent apps**, and **code-heavy / state-light** (doing most work on stack variables and `.rodata` tables, touching globals rarely). Leave global-heavy libraries like `libc-arm.lib` / `libc-riscv.lib` (`printf`, `malloc`, `errno`, `stdio` buffers) unmarked so they stay on the trap-free `FK_LIBUNIT` path.

## 9.3 Shell Commands & Built-In Self-Tests

You can inspect and manage shared libraries live from the RP2350 shell:

```text
exec shx-arm.elf                 # Auto-discovers, copies, links shc as FK_LIBSHARE, runs
exec -l alt2-arm.lib alt-arm.elf # Overrides symbol tie-breaking at exec time (no rebuild!)
lib ls                           # Lists SD .lib files, per-slot units, and FK_LIBSHARE fixed VAs
lib rm shc-arm.lib               # Drops FK_LIBSHARE + dependent apps (refuses if share_busy!)
flash                            # Shows Flash App Store usage, entries, and free extents
free                             # Shows SRAM Arena (TLB frames + Proc Pool), Cache Data, PSRAM
```

The firmware's built-in `--all` self-test and `tests/rp2350-unix-mixt/test-shell.py` actively prove every guarantee described in this document on both ARM and RISC-V roots:

1. **Fixed VA & fresh state (`shx-arm.elf` / `shx-riscv.elf`):** Verifies `&s_base` lies in `0x6F000000`–`0x6FEFFFFF`, starts at `7`, increments to `8`, and resets to `7` on the next run.
2. **C++ single-copy fixture (`sh-cppsh-arm.elf` / `sh-cppsh-riscv.elf`):** Verifies global constructor execution, vtable dispatch, and `new`/`delete` inside a `.unix_share` C++ library.
3. **Concurrent multi-app execution (`cb` + `shx` simultaneously):** Spawns two *different* apps at once on the exact same `FK_LIBSHARE` `shc` entry (for both ARM and RISC-V), proving both run concurrently with completely isolated private state.
4. **Direct two-ASID kernel CoW proof (`main.cpp` lines 12537–12575):** Maps the live `FK_LIBSHARE` Flash template into two fresh `tlb_space_t` spaces (`sa`, `sb`) at the same `share_va`, writes distinct values (`w1`, `w2`) via `tlb_write`, confirms `tlb_read` returns independent private values in each space, and verifies the Flash template itself remains byte-for-byte unchanged.

**Code:** `tests/rp2350-unix-mixt/libs/shared/shc.c`, `libs/shx.c`, `libs/cb.c`, `libs/libcppsh/src/widget.cpp`; `tests/rp2350-unix-lite/main.cpp` (`lib ls`/`lib rm` handlers & boot self-test); `tests/rp2350-unix-mixt/test-shell.py`.

---

# 10. Compiling & Running the Same Apps and Libraries on Native Linux

A core project rule is that **every app and shared library written for RP2350-UnixMixt must also compile and run natively on a standard Linux PC**—without maintaining separate codebases. This lets developers catch compiler errors, symbol bugs, and logic regressions in seconds before flashing hardware.

![One C/C++ source tree compiled for RP2350 (.elf/.lib) and native Linux (bin/.so)](figures/shlib_guide/08_host_linux_portability.svg){width=100%}

## 10.1 How One Source File Targets Both RP2350 and Linux

Library and app sources follow a minimal `#ifdef __linux__` convention (`tests/rp2350-unix-mixt/host/unix_host.h` and `docs/new_app.md` §2.1):

```c
#ifdef __linux__
#include "../host/unix_host.h"   /* Maps libunix calls onto Linux POSIX/pthreads */
#else
#include "unix.h"                /* RP2350 libunix syscall table */
#endif

#ifndef __linux__
UNIX_APP_NEEDS (.stack = 8192, .heap = 512, .thread_stack = 8192);
#endif
```

- **Library sources stay pure standard C/C++:** Most libraries (`shc.c`, `shp.cpp`, `shq.cpp`, `cbk.c`, `cppsh`, `c1/c2/cpp3`) need **zero** `#ifdef __linux__` changes at all. Even the `.unix_share` section attribute in `shc.c` compiles cleanly on Linux and is harmlessly ignored by Linux's dynamic linker (`ld.so`).
- **Small target-only guards where hardware addresses differ:** For example, `shx.c` checks that `&s_base` lies in `0x6F000000`–`0x6FEFFFFF` on the RP2350, and skips that fixed-window address assertion under `#ifdef __linux__` while still verifying identical functional check results (`shc_sum`, `shc_bump`). Similarly, `libs/libc/sys.c` (the RP2350 newlib syscall shim) has an empty host branch because Linux apps link glibc directly.

## 10.2 How `.lib` Concepts Translate to Native Linux `.so`

`tests/rp2350-unix-mixt/host/Makefile` compiles the exact same sources into standard Linux binaries (`build/host/bin/`) and shared objects (`build/host/lib/lib*.so`):

| Feature | On RP2350-UnixMixt | On Native Linux (`host/Makefile`) |
|---|---|---|
| **Library build** | `-fno-pic -ffreestanding -r -T app_elf.ld` + `objcopy --localize-symbols` → `name-ISA.lib` | `gcc`/`g++ -O2 -fPIC -shared` → `libname.so` (standard `ET_DYN` with GOT/PLT) |
| **App linking & discovery** | No `-l` at build time; `exec` auto-discovers `.lib` files on microSD by unresolved symbols | Standard `-Lbuild/host/lib -Wl,-rpath,build/host/lib -Wl,--no-as-needed -lshc ...` |
| **Single-copy code + private data** | Flash XIP `FK_LIBSHARE` + Soft-MMU CoW at fixed VA `0x6F001000+` | Linux hardware MMU maps `.text` shared across processes and `.data`/`.bss` private CoW |
| **App-callback library (`cbk` → `cb`)** | `lib_scan()` detects app import and links `cbk` inside `cb`'s `FK_APP` extent | `cb` is linked with **`-rdynamic`** so `libcbk.so` resolves `app_cb` / `app_tag` from the executable |
| **Cyclic libraries (`c1 ↔ c2 ↔ cpp3`)** | Grouped into one atomic `FK_LIBUNIT` by `lib_scan()` | Built as `libc1.so`, `libc2.so`, `libcpp3.so` and linked together (`-lc1 -lc2 -lcpp3`) |
| **C++ exceptions across libs** | `.ARM.exidx` refcounted / RISC-V `crtbegin` + `.eh_frame` | Compiled with `-fexceptions -frtti -fPIC -shared` (`libcppeh.so`, `libehx.so`) |
| **Alternative library (`alt1` / `alt2`)** | Runtime `exec -l alt2-arm.lib alt-arm.elf` | Linked with `-lalt1` (or overridden at runtime via `LD_PRELOAD`) |
| **C library (`libc` / `libm`)** | `libc-{arm,riscv}.lib` (newlib-nano) & `m-{arm,riscv}.lib` | Host glibc & `-lm` (`nl.c` links host libc directly) |

## 10.3 Building and Running the Host Gate

From the repository root, two commands build and verify every portable app, every `.so` library fixture, and every library test app natively on Linux:

```sh
make -C tests/rp2350-unix-mixt/host          # Builds build/host/bin/* and build/host/lib/*.so
make -C tests/rp2350-unix-mixt/host test     # Runs run_host_tests.py (44 passed / 0 failed)
```

You can also run any compiled binary directly from your Linux shell (rpath points straight to `build/host/lib/`):

```sh
./build/host/bin/shx                         # Uses build/host/lib/libshc.so
./build/host/bin/cb                          # Uses libcbk.so (-rdynamic callback) + libshc.so
./build/host/bin/sa && ./build/host/bin/sb   # C++ shared libraries libshp.so / libshq.so / libshc.so
./build/host/bin/bigcpp                      # C++ interpreter linked against libbc{sha,lz,math}.so
```

**Code:** `tests/rp2350-unix-mixt/host/unix_host.h` (`UNIX_APP_NEEDS`, `host_mmap()`); `tests/rp2350-unix-mixt/host/Makefile` (all `.so` & host bin targets, `-rdynamic`, `HOST_RPATH`); `tests/rp2350-unix-mixt/host/run_host_tests.py`.

