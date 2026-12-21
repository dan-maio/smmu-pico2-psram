---
title: "execution_steps"
subtitle: "How an app and its libraries run: from Flash to exit"
date: "21 December 2026"
---

# Overview of the path

```text
Power-on / Flash
  → kernel boots from Flash (XIP) and mounts SD + app store
  → shell runs `exec APP.elf`
  → read & validate ELF
  → find & link APP + LIBs
  → load / flash-cache APP + LIBs
  → create process (SRAM pool block, TLB address space, threads)
  → run APP (native or guest on Core 1)
  → exit / cleanup / cache remains
```

Each step is added to this document when requested.

![Full app lifecycle: Flash → exec → libraries → link/cache → launch → run → exit/reap](execution_steps_figures/00_overview.svg){width=100%}


# Step 1 — What is already in Flash before `exec` runs

![Step 1 — What is where at power-on: Flash, app store, SD card, PSRAM and SRAM](execution_steps_figures/01_flash_memory.svg){width=100%}


## 1.1 The RP2350 starts by reading Flash

The RP2350 boots from its boot ROM and looks at the image in **QSPI Flash at
`0x10000000`**. At the start of the image is the **`IMAGE_DEF`** block; it
tells the ROM which ISA this firmware image is:

- **ARM root** → both cores start as Cortex-M33;
- **RISC-V root** → both cores start as Hazard3.

That is why the same source tree produces two firmware images:

- ARM root: `build/arm/rp2350-unix-lite.elf`
- RISC-V root: `build/riscv/rp2350-unix-mixt-rv.elf`

## 1.2 The kernel itself runs from Flash

On this branch (`micro-os-tlb-smmu-code-reloc-dyn`, a copy of
`micro-os-tlb-smmu-elf-opt-dyn-share-stream_reloc`), **the OS kernel is
executed in place from Flash (XIP)**. It is not copied wholesale into SRAM.

Only a few very hot pieces are copied into SRAM so they run without Flash wait
states:

- the software-MMU trap handler and soft-TLB code (`libtlb_smmu` hot code),
- the PSRAM/QMI initialization code (`.psram_ram`),
- the flash writer / flash-safe functions (so they can erase/program Flash
  while not executing from it),
- the small opposite-ISA guest supervisor (`arm_sup` / `rv_sup`).

## 1.3 What sits in Flash besides the kernel

Roughly, the 16 MB Flash is used as:

```text
0x10000000  Kernel image: vectors, IMAGE_DEF, OS code/rodata
            plus (ARM root) rv_sup_xip C++ runtime area
0x10400000  12 MB "app store"
            - cached apps (linked code + constants + initial globals)
            - shared library units (per-slot FK_LIBUNIT or global fixed-VA FK_LIBSHARE)
            - copies of .lib files from SD
            - data files created with `flash put`
```

The **app store** is a cache built at runtime. It is not created when the
firmware is compiled; it is filled the first time an app or library is used.

## 1.4 What sits on the SD card

The SD card's **FAT32 Partition 1** contains the original files:

- `name-arm.elf`, `name-riscv.elf` — application files,
- `name-arm.lib`, `name-riscv.lib` — library files,
- user files, data files, uploaded files.

The OS mounts this FAT32 partition at boot. The Flash app store is an
additional **fast cache/store** built from those SD files, so later executions
can run directly from Flash without reading the app/library from SD again.

## 1.5 The app store directory

The 12 MB app store has a small **directory** (two alternating copies, each
with 256 × 64 B slots; slot 0 is a superblock, leaving 255 usable entries).
Each entry records things like:

- file name and key (size, CRC32, ISA, build ID),
- kind: `FK_APP` (app), `FK_LIBUNIT` (linked shared library unit per slot), `FK_LIBSHARE` (global fixed-VA shared library unit),
  `FK_LIBFILE` (copy of a `.lib` file), data file,
- Flash extent (sector range),
- entry point, initial `.data`/.bss info,
- PSRAM globals address,
- constructor/destructor ranges,
- CRC to detect a torn entry.

An entry is written **last**, after its code/data, so a power loss during
writing leaves no usable half-entry.

## 1.6 Where the app/library code will eventually live

Before the first `exec`, nothing is running yet. When an app runs, the system
will place it in one of these places depending on the situation:

- **Flash cache (normal path):** the app file is opened as a FAT source;
  linked code/constants are streamed directly into a flash extent and run
  from Flash XIP, with no whole-file or 256 KB code staging copy. Globals
  live in a PSRAM Cache Data block, or a fixed-VA template for `.unix_share`.
- **PSRAM app area (fallback):** first 256 KB is used for RAM-loaded code
  and temporary streaming buffers (FAT cluster map, SCL sink/scratch, exidx);
  the fallback reads the app file into the 512 KB app area at `0x11080000`
  and runs code from PSRAM.
- **SRAM pool:** the process's globals, heap, and main stack (and its code too
  if it requests `UNIX_CODE_IN_SRAM`, or without PSRAM).
- **PSRAM library window:** each process slot has a 64 KB window for
  per-slot shared libraries' globals and headers.
- **Fixed-VA shared data (VRAM):** `0x6F000000`–`0x6FEFFFFF` (15 MB below
  the top 1 MB named SHM) holds the per-process `__unix_sys` word at
  `0x6F000000` and private CoW data mappings for `.unix_share` libraries
  (`TLB_LIB_FIXED_BASE/SIZE`, `TLB_MAP_LIB`).
- **Opt-in executable PSRAM code arena (`UNIX_CODE_PAGED`):** with
  `code_arena_kb > 0` in `os_config.json` (current `512`; `0` disables the arena/runtime),
  `cmake/os-config.cmake` derives `CODE_ARENA_BASE`, `CODE_ARENA_PAGES`,
  `CODE_ARENA_META_KB`, `CODE_ARENA_STAGING_BASE` and `CODE_ARENA_DESC_BASE`,
  inserting the arena + reserved 4 KB PSRAM staging slot (active page-in
  staging is 4 KB SRAM) + 16-byte/page descriptor metadata after the
  heap/library area and shifting `TLB_PSRAM_SWAP_OFF` /
  generated `PSRAM_SWAP_MB_STR` downward. The portable page manager is
  `tlb_smmu/code_vmem.c`; runtime callbacks/hooks and `codetest` are gated by
  `CODE_ARENA_PAGES > 0`. A native single-module app with
  `UNIX_CODE_PAGED` and a page-separated layout (fixtures
  `tests/rp2350-unix-mixt/paged/`: `paged.c` and normal libunix
  `paged_main.c`) stream-links on first `exec` into a persistent `FK_APP`
  Flash extent, reuses the cached arena `code_base` span on later runs
  (`code_vmem_alloc_span_at`), keeps globals in a PSRAM `Cache Data` block,
  installs fixed RO pages resident and demand-pages RX pages through the
  fault hooks (Flash XIP → 4 KB SRAM `s_code_stage` → cached PSRAM arena);
  the live span and backing map are freed on exit while the Flash entry stays
  cached (older PSRAM-backed `paged_load` remains the no-Flash fallback).
  Other apps still choose Flash XIP, the existing PSRAM app area, or SRAM;
  general SCL page-aware/arbitrary-layout loading, PSRAM/SD code stores,
  eviction/shootdown, guest/multi-core paging and dynamic OS admission remain
  pending (`code-vmem-smmu.md` §11).

## 1.7 What is ready when the shell prompt appears

After boot and the built-in self-test, the OS has:

- mounted FAT32 on SD Partition 1,
- initialized the Flash app store directory,
- set up the PSRAM partitioning (L2 page tables, app area, library windows,
  optional code arena when `code_arena_kb > 0` (current `512`), swap tier; baseline
  `code_arena_kb = 0` keeps the 5.5 / 6.5 MB nominal swap tiers unchanged),
- initialized the SRAM process pool and process descriptors: OS-decided
  dynamic process admission up to `MAX_PROC_SLOTS = 16` (`max_procs` optional
  cap default 0; descriptors allocated from the pool, runtime library-window
  bitmap of 8 × 64 KB by default, dynamic guest task IDs, 64 TLB thread
  binds; `code-vmem-smmu.md` §3.1.3.1/§11),
- installed the software-MMU trap window (`0x60000000`–`0x6FFFFFFF`),
- started the shell (whose command list includes `codetest`; it requires
  `code_arena_kb > 0` and reports disabled when `code_arena_kb = 0`):
  - `rp2350-arm:/# `
  - `rp2350-riscv:/# `

At this moment, an app is still just a file waiting in FAT32 (and possibly
already copied in the Flash app store from an earlier run).

## Codebase / docs involved

- Boot image and `IMAGE_DEF`: CMake build, linker scripts
  (`tests/rp2350-unix-lite/unix.ld`, linker/startup files), docs
  `psram_flash_apps_design.md` §6.
- Flash app store and directory: `tests/rp2350-unix-lite/main.cpp` (flash
  store code, `cache_*`, `libfile_*`, `flash_*`),
  `tlb_smmu/src/ports/flash_rp2350.cpp` (Flash writer in SRAM), docs
  `psram_flash_apps_design.md`.
- Libraries and store entries: `docs/libraries.md`.
- Loader and ELF rules: `docs/elf_combinations.md`,
  `tests/rp2350-unix-lite/main.cpp`.
- Code arena config/core/design: `os_config.json` (`code_arena_kb`),
  `cmake/os-config.cmake`, `tlb_smmu/code_vmem.c`,
  `tlb_smmu/include/tlb_smmu/code_vmem.h`, `code-vmem-smmu.md` (§11
  implementation status; §3.1.3.1 dynamic admission implemented).
- Boot/flash/build workflow: `README.md` §§6–7.

# Step 2 — `exec APP.elf`: read the file, validate it, and find its memory needs

![Step 2 — exec reads the ELF from FAT32, validates it, and reads UNIX_APP_NEEDS](execution_steps_figures/02_exec_pipeline.svg){width=100%}


## 2.1 The shell takes the command and reserves a process slot

When the user types:

```text
rp2350-arm:/# exec hello-arm.elf arg1 arg2
```

the shell:

1. finds a free pointer-table entry (`proc_find_free_slot()`, scanning the
   `MAX_PROC_SLOTS = 16` slots) after reaping finished processes; admission
   is then decided from runtime resources in `proc_spawn` / `proc_launch`
   (`max_procs` optional cap default 0; descriptor, SRAM pool blocks, TLB
   space/thread bind, library window, guest task, code-arena span);
2. if all 16 slots are occupied or the optional `max_procs` cap is reached,
   prints `exec: all 16 process descriptors busy (use 'ps' / 'kill')` and
   stops; a resource admission failure prints a specific `exec: ...` error
   and releases any partial allocation;
3. calls `proc_spawn(slot, filename, nargs, args)`.

`spawn app1.elf app2.elf ...` does the same thing for each file, one free
slot at a time.

`exec` does **not** wait for the app to finish: after `proc_spawn()` succeeds
the shell prints `started [pid=...] ...` and returns to the prompt. The user
can run `kill`, `ps`, `wait`, or other `exec` commands later.

The command line is copied into the slot (`unix_args_t`): the file name
becomes `argv[0]`, followed by the arguments. Later `main(argc, argv)` will
read these strings from the slot.

## 2.2 Reserve a temporary buffer and read the app file from FAT32

On the normal flash-cache path with PSRAM, `proc_spawn()` first opens the
`.elf` as a FAT `byte_source` (`fat32_file_open` + cluster map:
`fat_byte_source`); it reads the ELF header, section headers, symbols and
section bytes on demand without allocating a whole-file buffer. The cache
lookup computes the file CRC by streaming the source, and a miss measures
and stream-relocates directly into flash. Small temporary buffers (cluster
map, workspace, 4 KB sink sector, SCL scratch, exidx entries) come from
`tmp_mem` (PSRAM app area first, SRAM pool fallback).

Only the fallback path (cache off/failed or `UNIX_CODE_IN_SRAM`) reserves
RAM for the whole file:

- **With PSRAM available:** `proc_spawn()` asks the PSRAM app area
  (`s_area`, the 512 KB area at `0x11080000`) for its **largest free
  4 KB-aligned gap** (`blk_take_largest()`). The gap is reserved while this
  exec is loading.
- **Without PSRAM, or if the app area has no gap:** it takes the **largest
  free block in the SRAM process pool** instead. That block will become the
  process's own block; code, globals, heap, and stack will all be placed
  inside it.

Then, under the filesystem mutex, it calls:

```c
fat32_read_file (&g_fs, filename, area, area_sz, &flen)
```

This reads the `.elf` file from **FAT32 Partition 1 on the SD card** into the
reserved buffer, up to the buffer size.

Errors are reported immediately:

- `exec: cannot read 'X' from FAT32` — file missing/could not be read;
- file shorter than 52 bytes — not even an ELF header;
- file fills the whole buffer — `exec: 'X' is too big (...)`.

Notice: the file is read from the **SD card** here, not from the Flash app
store. The Flash app store is checked later (Step 4) as a cache.

## 2.3 Validate that the file is an app ELF and decide native or guest

The OS checks the first four bytes for the ELF magic:

```text
7F 'E' 'L' 'F'
```

If it is not ELF, `exec` refuses it:

```text
exec: 'X' is not an .ELF app (an ELF relocatable object, docs/new_app.md)
```

It then reads the ELF header's `e_machine` field (bytes 18–19):

| `e_machine` | Meaning |
|---:|---|
| 40 | `EM_ARM` — Arm Cortex-M33 app |
| 243 | `EM_RISCV` — Hazard3 RISC-V app |

Anything else is refused:

```text
exec: 'X' is an ELF file for neither ARM nor RISC-V (e_machine N)
```

It then compares the app's ISA with the booted root's ISA
(`ROOT_RV` on the RISC-V build):

```c
is_guest_app = (machine == 243u) != (ROOT_RV != 0);
```

That gives the four cases:

| Booted root | App ELF machine | Result |
|---|---|---|
| ARM root | `EM_ARM` (40) | native app on Cortex-M33 |
| ARM root | `EM_RISCV` (243) | guest app on Core 1 under `rv_sup` |
| RISC-V root | `EM_RISCV` (243) | native app on Hazard3 |
| RISC-V root | `EM_ARM` (40) | guest app on Core 1 under `arm_sup` |

The ELF is expected to be an **ELF relocatable object (`ET_REL`)**, built
with `gcc -r`, not a fully linked executable. It may have at most 64
sections and must contain the symbol `app_entry`. Those structural checks and
the relocation checks happen when SCL's loader (`scl::reloc`) actually links
it (Step 4).

## 2.4 Move the file to the end of the area and read `UNIX_APP_NEEDS`

The loader needs the **start** of the reserved area for the linked code (and,
in some cases, globals). So the raw file is moved to the end of the area:

```c
file_at = (area_sz - flen) & ~3u;       // 4-byte aligned offset
memmove (area + file_at, area, flen);
```

The file at `area + file_at` is now the "upper" part; the space below it is
available for what the linker will build.

Next `elf_needs()` scans the ELF section table for the section named
`.unix_needs`, the record produced by the `UNIX_APP_NEEDS(...)` macro.

If the section exists and has valid magic/version, it reads a
`unix_needs_t` record:

```c
struct unix_needs_t {
    uint32_t magic;
    uint32_t version;
    uint32_t stack;
    uint32_t heap;
    uint32_t thread_stack;
    uint32_t flags;          // bits: UNIX_CODE_IN_SRAM / _PAGED / _OVERLAY
    uint32_t overlay_pages;  // ABI v2: reserved overlay-window pages
};
```

Fields left at zero take defaults from `os_config.json`:

- main stack: **16 KB** default;
- heap: **8 KB** default (both ISAs; native grows up to 7 regions, guests up to 4 via RPC);
- second-thread stack: **4 KB** default;
- `UNIX_CODE_IN_SRAM` flag: false by default.

The sizes are normalized for the pool:

- each size is rounded **up to 32 bytes** (the pool's alignment);
- stacks are capped at **64 KB**;
- heap is capped at the pool size.

Example:

```c
UNIX_APP_NEEDS (.stack = 8192, .heap = 32768);
```

## 2.5 Special case: an app that asks for its code in SRAM

If the app declared `UNIX_CODE_IN_SRAM` (or a benchmark forced this mode):

- the file is moved out of the PSRAM app-area gap into the **largest free
  block of the SRAM pool**;
- the PSRAM gap is released;
- the whole app (code + globals + heap + stack) will live in one SRAM pool
  block;
- it is **never cached in Flash** and does not load libraries.

If the file is too big for the pool's largest free block, `exec` reports how
many bytes the file needs and stops.

## 2.6 What has been decided at the end of Step 2

At this point:

- a process slot is reserved;
- the `.elf` file is in RAM (PSRAM app-area gap or SRAM pool block);
- the OS knows the app's ISA (native or guest);
- the OS knows the app's requested stack, heap, second-thread stack, and
  `UNIX_CODE_IN_SRAM` flag;
- the file has been moved to the top of its temporary area, leaving space
  below for linked code/globals;
- the next decisions are:

  1. find the libraries the app imports from its undefined symbols
     (`lib_scan`) — Step 3;
  2. check/build the Flash code cache or link in PSRAM (`cache_lookup` /
     `cache_build` / `elf_load`) — Step 4;
  3. create the process and start it (`proc_launch`) — Step 5.

## Codebase / docs involved

- Shell `exec` / `spawn` handlers and `proc_spawn()`:
  `tests/rp2350-unix-lite/main.cpp` (`proc_find_free_slot`,
  `proc_spawn`, `proc_launch`).
- File read from FAT32: `tests/rp2350-unix-lite/fat32.cpp` /
  `fat32.h` (`fat32_read_file`).
- ELF checks, `e_machine` values, `app_entry`, `UNIX_APP_NEEDS`:
  `tests/rp2350-unix-lite/unix_abi.h`, `tests/rp2350-unix-lite/main.cpp`
  (`elf_needs`, `app_needs_t`), `docs/elf_combinations.md` §§3.1–3.2,
  `docs/new_app.md` §13.
- PSRAM app area and SRAM pool allocators:
  `tests/rp2350-unix-lite/main.cpp` (`app_area_ok`, `s_area`, `pool()`,
  `blk_take_largest`, `blk_alloc`), `os_config.json` (`app_area_kb`,
  `max_procs`, `code_arena_kb`, default stack/heap sizes).

# Step 3 — Find the app's libraries from its undefined symbols

![Step 3 — Library discovery, closure graph, shared vs per-app and cycle units](execution_steps_figures/03_lib_graph.svg){width=100%}


## 3.1 What the app imports and what the runner already provides

An ELF relocatable file has two kinds of global symbols:

- **defined** — the file exports this symbol;
- **undefined** — the file imports this symbol and needs someone else to
  provide it.

`lib_scan()` starts by walking the app's global symbol table
(`elf_each_global`). For each undefined symbol it asks:

```c
lib_os_has (guest, name)
```

`lib_os_has()` checks what will run the app:

- for a **native app**, the OS's export table (`g_app_exports` plus the math
  exports in `g_lib_exports`): `printf`/libunix calls go through
  `__unix_sys`, while symbols such as `malloc`, `new`, C++ runtime,
  `__unix_exit`, math helpers come from the OS;
- for a **guest app**, the supervisor's export table (`arm_sup_exports.h`
  for an ARM guest on the RISC-V root, `rv_sup_exports.h` for a RISC-V
  guest on the ARM root).

Only the undefined symbols that the OS/supervisor does **not** provide are
"missing" — those are what libraries may supply.

If there are **no missing imports**, no library is looked for at all:
`lib_scan()` returns 0 immediately and `exec` continues without libraries.

## 3.2 Reserve space for module sets and list the card's library files

If libraries are needed, the app-area layout is checked first:

- two `reloc::module_set` objects are reserved at the top of the reserved
  app-area gap (`s->set[0]` for shared libraries, `s->set[1]` for the
  app's own group);
- the area must still have at least 4 KB below them for linked code.

Then `exec` scans the **root directory of FAT32 Partition 1** with
`fat32_list_root()`.

It selects only files whose names end with the suffix of the app's ISA:

- `-arm.lib` for an ARM app;
- `-riscv.lib` for a RISC-V app,

case-insensitively. Directories are skipped. The root library files are
counted and listed into the workspace dynamically (no fixed 24-file cap);
the selected closure is still capped at 15 libraries (`kMaxLibs` 16).

Each candidate must be a real library of the app's ISA:

- at least 52 bytes (ELF header);
- starts with the ELF magic `7F 'E' 'L' 'F'`;
- `e_type == ET_REL` (1, a relocatable object);
- `e_machine` matches the app's ISA (40 ARM or 243 RISC-V).

Anything else is skipped with a message:

- `exec: 'X' is not a library: not used` (too small);
- `exec: 'X' is not a library of this ISA: not used` (wrong ELF type/ISA).

## 3.3 Where the library bytes come from: Flash copy or PSRAM app area

There are two paths depending on whether the Flash app store is usable
(`libfile_store_ok()`):

### With the Flash app store

For each candidate library file, `libfile_get(name, size)`:

1. computes the file's key from the card: name, size, CRC32;
2. searches the Flash app store's directory for an `FK_LIBFILE` entry
   with the same name and key;
3. if a matching copy exists, it is **pinned** (cannot be evicted during
   this exec) and its bytes are returned straight from Flash (XIP);
4. if not (or the card file changed), the file is copied from FAT32 into a
   fresh app-store extent in 512-byte pieces, CRC-checked, and its directory
   entry is written last. `exec` prints:

   ```text
   copying libname-arm.lib to the app store (N KB)
   ```

The linker then reads the library directly from the Flash copy as a
`memory_byte_source`; its code streams into its flash extent, so the library
file itself uses no RAM, only a temporary extent if it has to be cached.

### Without the Flash app store

When the app store is off or unavailable, `exec` reads each `.lib` file
from FAT32 into the **PSRAM app area below the two `module_set`s**. The
read pointer (`lo`) moves downward for each file, and every file must fit
with the 4 KB reserved margin below the app file. If it does not fit:

```text
exec: 'X' (N bytes) ...: no room left in the app area to read it
```

## 3.4 Build the closure graph: which libraries are needed

Starting from the app's missing imports, `lib_scan()` builds a **closure**
graph:

1. For each missing symbol name, search the candidate library files in
   the **order they appear in the SD directory**.
2. The first library file that defines the symbol is selected:
   - add it to the ordered list `order[]` if not already taken;
   - record an edge `dep[importer][dependency] = true` when the importer
     is a library (the app itself is `k = -1`, so no `dep` edge from it).
3. That newly chosen library's own undefined symbols are then processed in
   the same way: its missing names can pull in more libraries.
4. Stop when every import has either found a library or nothing defines it.

Limits:

- at most **15 libraries per app** (`kMaxLibs = 16`; one place is reserved
  for the app in a group). If more are needed:

  ```text
  exec: 'X' needs more than 15 libraries
  ```

- a symbol that no library defines is **not** an error here; it is left
  for the linker/loader, which later reports `unresolved import: ...`.

A module's own definitions are never searched for its own imports: a call
inside a library stays inside that library.

The result for each selected library `q` is stored as:

```text
s->f[q]      pointer to its ELF bytes
s->size[q]   byte length
s->name[q]   file name
s->crc[q]    CRC32 of the library file
s->dep[q][d] q directly imports from library d
```

## 3.5 Decide shared libraries versus per-app libraries

The closure is also a dependency graph: `A → B` means library A imports
something B defines.

First, `exec` detects which libraries import from the **app itself**:

- a symbol imported by a library is checked against the OS/supervisor,
  then all libraries in the closure;
- if none defines it but the **app** does, then `app_dep[q] = true`.

Why this matters: that library's code contains an address/reference to a
symbol defined by the app, so the library cannot be shared between
different apps — it must be linked together with *that* app.

Next, `exec` computes transitive reachability (`s->reach`) from direct
edges `s->dep`.

A library `q` is **per-app** if:

- `q` itself imports from the app (`app_dep[q]`), **or**
- `q` can reach, directly or through other libraries, any library that
  imports from the app.

Every other library is **shared**:

```text
shared[q] = !per_app
```

The number of per-app libraries is `s->napp`.

### Example from the docs

- `shp` is used by `sa-arm.elf` and `sb-arm.elf`, imports nothing from an
  app → **shared**; one copy per process slot can serve every app.
- `shq` imports from `shp` → also shared if nothing it reaches imports
  from the app.
- `cbk` imports `app_cb` and `app_tag` (defined by `cb-arm.elf`) → per-app;
  linked with `cb-arm.elf`.
- `shc`, which `cbk` and `cb` both import from, stays **shared**; it also
  carries the `.unix_share` marker, so its unit becomes one global fixed-VA
  `FK_LIBSHARE` entry per ISA rather than a per-slot `FK_LIBUNIT`.

After the reachability split, `lib_scan` propagates the fixed-VA marker
(`share[]` from the `.unix_share` ELF section into `unit_share[]`): a unit
uses the fixed-VA path only when all its members are shared, marked and
every unit it imports from is fixed-VA too. Otherwise it stays on the
ordinary per-slot path; app-importing or mixed units stay per-app/per-slot.

## 3.6 Group cycles into units and order units by dependency

Some libraries import from each other in a cycle, for example
`c1 → c2 → cpp3 → c2`. They cannot be linked separately one at a time, so
`exec` groups them into one **unit**:

- a unit is one library, or all libraries in a mutual-reachability cycle;
- every library gets `s->unit[q]` (unit id), and `s->nunits` is the number
  of units.

Units are then ordered in `s->uorder[]` so that a unit comes **after**
every unit it imports from (dependency-first). This order is used later
when linking units, running constructors, and storing unit entries in the
Flash app store.

## 3.7 What has been decided at the end of Step 3

At this point `lib_scan_t s_scan` knows:

- the exact set of library files needed by this app, in discovery order;
- each library's ELF bytes (in Flash store copy or PSRAM app area), name,
  size, and CRC32;
- which libraries are **shared** (`shared[q] = true`) — candidates for a
  per-slot linked unit in Flash;
- which libraries are **per-app** (`shared[q] = false`, count `napp`) —
  they will be linked together with the app;
- the unit grouping of cycles (`unit[]`, `nunits`, `uorder[]`);
- the lowest file offset used in the PSRAM app area (`files_lo`) for the
  fallback path; the cache path uses a small workspace instead, so streamed
  code is not bounded by it.

The next decisions are:

1. try the Flash code cache for this slot: if the app and its units are
   already cached and unchanged, run from Flash with fresh globals
   (Step 4, cache hit);
2. if missing, link shared units for the slot and/or link the app with its
   per-app libraries, write the linked code to Flash extents, and record
   directory entries (Step 4, cache miss);
3. if Flash cache cannot be used, link everything for this run in PSRAM
   (Step 4 fallback).

## Codebase / docs involved

- `lib_scan()`, `lib_os_has()`, `lib_list_cb()`, `libfile_get()`,
  `elf_defines()`, `elf_exidx_bytes()`, `lib_ctor_order()`:
  `tests/rp2350-unix-lite/main.cpp`.
- Library file format and symbol rules: `docs/libraries.md` (“What a
  library is”, “Who exports what”, “Finding the libraries”, “Shared or per
  app”).
- Guest supervisor export tables: `tests/rp2350-unix-lite/rv_sup/`
  (`rv_sup_exports.h`), `tests/rp2350-unix-mixt/arm_sup/`
  (`arm_sup_exports.h`), `tests/rp2350-unix-mixt/shared/guest_bridge.h`.
- ABI and ELF/machine constants: `tests/rp2350-unix-lite/unix_abi.h`,
  `docs/elf_combinations.md` §3.1.
- Store entry kinds and pinning: `docs/libraries.md` (“The store”),
  `docs/psram_flash_apps_design.md` §6, `tests/rp2350-unix-lite/main.cpp`
  (`libfile_store_ok`, `libfile_get`, `pin_extent`).
- Build rules for libraries (`-r`, strip/localize exports):
  `tests/rp2350-unix-mixt/elf-app.mk`, `tests/rp2350-unix-mixt/libs/`.

# Step 3.8 — Who decides where the app's code runs, and why

![Step 3.8 — Placement decision tree: Flash XIP, PSRAM app area or SRAM pool](execution_steps_figures/03b_placement_decision.svg){width=100%}


The OS loader decides automatically during `exec`; the app does not choose
its load address. The loader code is `proc_spawn()` and the `cache_*`
functions in `tests/rp2350-unix-lite/main.cpp`. The app has only one optional
vote: `UNIX_CODE_IN_SRAM` in `UNIX_APP_NEEDS`.

There are two separate decisions:

1. **Which CPU/ISA runs the app** — from the ELF header `e_machine`:
   - matches the root ISA → native µOS++ thread;
   - other ISA → guest on Core 1 under `arm_sup` / `rv_sup`.
2. **Where the app's code runs** — decided by the loader from available
   memory, Flash cache state, and the app's optional flag.

## Decision order

```text
exec APP.elf
  │
  ├─ 1. UNIX_CODE_IN_SRAM requested?
  │       YES → whole app in one SRAM pool block
  │              (code + globals + heap + stack; no libraries, no Flash cache)
  │
  ├─ 2. PSRAM usable and a free PSRAM app-area gap exists?
  │       NO → whole app in one SRAM pool block
  │              (also the no-PSRAM fallback)
  │
  ├─ 3. Flash app store ready and cache enabled?
  │       NO → link app + libraries in the PSRAM app-area gap
  │              (code runs from PSRAM; globals in SRAM pool)
  │
  └─ 4. Try the Flash code cache:
          ├─ cache_lookup hit + enough RAM → code runs from Flash XIP
          └─ cache_lookup miss → cache_build links app + per-app libs
                for Flash, links per-slot shared units or global fixed-VA
                FK_LIBSHARE units, writes them to Flash
                → success: code runs from Flash XIP
                → failure: fall back to PSRAM app area (case 3)
```

## Why each choice

- **Flash XIP (preferred):** code/constants use zero SRAM/PSRAM; later `exec`
  on a cache hit needs no relocation; many apps coexist in the 12 MB store;
  both native and guest code fetch through the same XIP cache. Globals go to
  PSRAM Cache Data, heap+stack to the SRAM pool, per-slot shared library
  globals to the slot's 64 KB PSRAM window; `.unix_share` fixed-VA data is
  mapped privately in `0x6F000000`–`0x6FEFFFFF`.
- **PSRAM app area (fallback):** used when the Flash cache is off/not ready,
  the store is full, linking/cache build fails, the same app is already
  running from its single cached globals block, or a benchmark forces it.
  Code runs from cached PSRAM; globals+heap use one SRAM pool block and the
  main stack another. Code is linked again on every `exec`; blocks freed on
  exit.
- **SRAM pool (only when required/requested):** used for `UNIX_CODE_IN_SRAM`
  or when no PSRAM gap exists (including no-PSRAM boards). Fastest code, but
  scarce shared SRAM; whole file + placed code + globals + heap + stack must
  fit in one pool block, and such a program cannot use libraries or the Flash
  cache.

## What decides the other pieces

- **Globals:** cached app → its PSRAM Cache Data block; uncached app → its
  SRAM pool block; per-slot shared library globals → the slot's PSRAM library
  window; `.unix_share` fixed-VA library globals → private CoW VRAM pages in
  `0x6F001000+`; per-app library globals → with the app's globals block.
- **Heap and stacks:** from the SRAM pool; cached path uses separate heap
  and main-stack blocks (globals are in PSRAM Cache Data); fallback with
  PSRAM uses globals+heap block plus stack block; without PSRAM everything
  is in one block. Native heaps may grow into the ARM-only 1 MB PSRAM heap
  area; RISC-V native and guest heaps grow from the SRAM pool, guests up to
  4 extra regions via `RV_RPC_HEAP_GROW`.
- **Library code:** Flash XIP with a cached app/unit (`FK_APP`/`FK_LIBUNIT`/
  `FK_LIBSHARE`), or PSRAM without the store.

**Code arena is an opt-in paged-native path.** With `code_arena_kb > 0`
(default 0) the PSRAM layout reserves the executable arena after the
heap/library area. A native single-module app declaring `UNIX_CODE_PAGED`
and using a page-separated layout (fixtures `tests/rp2350-unix-mixt/paged/`: `paged.c`, normal libunix `paged_main.c`)
goes through `proc_spawn`'s code-arena branch: first `exec` stream-links
directly into a persistent `FK_APP` Flash extent, later runs reuse the cached
arena `code_base` span (`code_vmem_alloc_span_at`), globals persist in PSRAM
`Cache Data`, fixed RO pages stay resident, RX pages are demand-paged from
Flash through 4 KB SRAM `s_code_stage`, and the live span/backing map is
freed on exit (older PSRAM-backed `paged_load` remains the no-Flash
fallback). Other apps still use the Flash XIP, PSRAM app-area or SRAM paths
above; general page-aware/arbitrary-layout SCL loading, PSRAM/SD code stores,
eviction/shootdown, guest/multi-core paging and dynamic process admission
remain pending (`code-vmem-smmu.md` §3.1.3.1/§11).

## Who can influence it

- Programmer: `UNIX_APP_NEEDS(.flags = UNIX_CODE_IN_SRAM)` and stack/heap
  sizes (`UNIX_APP_NEEDS`).
- User: `flash clear` / `lib rm`, number of running apps, free PSRAM/SRAM/
  Flash.
- OS loader: makes the actual placement; apps never ask for an address.

Codebase / docs involved: `tests/rp2350-unix-lite/main.cpp` (`proc_spawn`,
`cache_lookup`, `cache_build`, `cache_start`, `cache_setup`, `elf_load`),
`docs/psram_flash_apps_design.md`, `docs/elf_combinations.md` §§3.2, 9.2,
`os_config.json` (`app_area_kb`, `sram_pool_kb_*`, `max_procs`,
`code_arena_kb`), `tlb_smmu/code_vmem.c`, `code-vmem-smmu.md`.

# Step 4 — Flash code cache: lookup, first-time build, or PSRAM fallback

![Step 4 — Cache lookup, cache build for Flash, and PSRAM fallback](execution_steps_figures/04_cache_flow.svg){width=100%}


## 4.1 What is stored in the app store

The 12 MB Flash app store at `0x10400000` contains these linked-entry kinds:

| Kind | Meaning |
|---|---|
| `FK_APP` | a cached app: linked code + constants + initial globals image + metadata (entry point, init/fini arrays, unwind table, needs, unit refs, library files); slot-bound (`reserved[0] = slot + 1`) if it uses per-slot units, otherwise global (`reserved[0] = 0`) |
| `FK_LIBUNIT` | an ordinary shared library unit linked for one process slot: code + sorted unwind table + export table + initial globals + metadata |
| `FK_LIBSHARE` | a globally shared fixed-VA unit (`.unix_share`): one flash code copy + sorted unwind table + export table + page-aligned zero-padded data template + fixed `share_va`; no slot (`reserved[0] = 0`) |
| `FK_LIBFILE` | a raw copy of a `.lib` file from the SD card (for linking without reading the card each time) |

Each entry has an extent (4 KB-aligned Flash sectors), an object header
(`flash_obj_hdr`) in the first sector, and a directory entry (64 bytes) whose
last field is a CRC. The directory entry is written **last**; an entry whose
CRC is invalid is ignored.

The app's cache **key** is:

- file name (case-insensitive hash),
- ISA (`e_machine`),
- file size and CRC32,
- OS build ID (`g_build_id` — hash of the OS export tables, guest
  supervisor binary, on the ARM root `rv_sup_xip`, and the store
  object-header format tag),
- if the app uses shared library units: the slot index (none for
  `FK_LIBSHARE`) and the extents/generations of those units.
At boot, directory entries whose object header cannot be read with the
current `flash_obj_hdr` layout (or whose kind is unknown) are dropped in one
directory commit before cached apps are counted or reserved; a clean store
gets no boot-time flash write.

A changed file, new OS build, changed library file, or changed shared unit
makes the old cache entry stale.

## 4.2 `cache_lookup` — is there a valid cached copy for this exec?

`proc_spawn` computes the app file's CRC32 by streaming its FAT source and
calls `cache_lookup(slot, filename, flen, crc, machine, hit)` when PSRAM and
the Flash cache are available. It computes the name hash and scans the
directory:

1. Find an `FK_APP` entry with matching name hash, ISA, size, CRC32,
   build ID, and slot binding (`reserved[0]` is 0 for any slot, or `slot+1`
   for a slot-bound entry).
2. Read its object header and verify the same fields and name.
3. Verify every recorded library file on the SD card still has the same
   size and CRC (`libfiles_same`).
4. Verify every referenced shared unit still exists in the store with the
   same extent and generation, and that its library files are unchanged.
5. Require `s_blk_owned[i]` — the app's PSRAM Cache Data globals block was
   reserved at boot (or by an earlier `cache_build`).
6. If the entry is already running from Flash (`extent_running`), return
   `-1` — one cached instance per app (it has a single globals block).

Results:

- **`1` — cache hit:** `hit` is filled with the directory entry and object
  header; `g_cache_hits++`. The globals block remains reserved for this
  start.
- **`0` — cache miss:** `g_cache_misses++`; `proc_spawn` will call
  `cache_build`.
- **`-1` — cannot use cache:** cache off/disabled, directory invalid, not
  ready, or the app is already running from Flash; caller uses the normal
  PSRAM/SRAM loader.

## 4.3 Cache hit — `cache_start`

On a hit, no relocation or linking happens:

1. Allocate the process's **SRAM** blocks, `heap` and `main stack`
   (`proc_take_sram`: below 8 KB from the top of the pool, bigger first
   fit from the bottom; the heap from the PSRAM heap area on the ARM root
   when the pool has no gap). If it fails, fall back.
2. **Globals:** copy the app's initial `.data` image from the app-store
   extent (`data_off`, `data_bytes`) into its PSRAM Cache Data block;
   zero the remainder (`.bss` / metadata).
3. `cache_setup()`:
   - for every per-slot `FK_LIBUNIT` referenced by the app, copy its initial
     globals from the unit's Flash extent into its range of the slot's
     64 KB library window, zero the rest; `FK_LIBSHARE` units copy nothing
     (their template stays in Flash and is mapped CoW at launch);
   - fill `lib_hdr_t` in the slot's library window (or in the app's globals
     block if the app uses only global fixed-VA units): `__unix_sys`, every
     library's constructor/destructor array in dependency order (units first,
     then per-app libraries), and ARM `.exidx` unwind ranges;
   - register ARM unwind tables once per shared code base (native
     `dl_exidx_register`; `FK_LIBSHARE` registration is refcounted across
     processes);
   - record `p->shares[]` refs and metadata for `FK_LIBSHARE` units;
   - set `p->code_base = kAppStoreBase + extent + code_off`;
   - set `p->entry_off`, `p->init_base`/`count`, `p->fini_base`/`count`,
     heap/stack pointers, and `p->globals_blk`/`globals_len`;
   - write `__unix_sys` in the globals block (or in the fixed `0x6F000000`
     page at launch) to the OS API table (native) or guest supervisor API
     word (guest).
4. `proc_launch()` creates the process: native thread or guest task. After
   `tlb_space_init`, `share_map_process` maps each `FK_LIBSHARE` data range
   at `share_va` (`TLB_MAP_FIXED|PRIVATE|DIRECT|LIB`) from its flash
   template, maps the `0x6F000000` page `ANON`, and patches `__unix_sys`
   with `tlb_write`.

The code says `from_flash = true`, `code_blk = nullptr`; instruction
fetches now go through the RP2350 XIP cache from Flash.

## 4.4 Cache miss — `cache_build` links for Flash and writes the store

If `cache_build` returns 0, the app runs from Flash. If it returns 1 (cannot
cache), `proc_spawn` falls back to the PSRAM loader.

### 4.4.1 Scan libraries and link shared units (per-slot or global fixed-VA)

`cache_build` calls `lib_scan()` (Step 3) to find the libraries and split them
into shared vs per-app and per-slot vs fixed-VA (`unit_share[]`). For each
**shared unit** in dependency order (`uorder`), `unit_get()` handles two
flavors:

**Per-slot unit (`FK_LIBUNIT`):**

- key = CRC/size of its library files, extents/generations of units it
  imports from, slot, build ID;
- if a matching `FK_LIBUNIT` already exists for this slot, reuse it
  (return its export-table address in Flash);
- otherwise measure and stream the unit's libraries as one group with SCL
  `reloc::measure_split_set_no_init` / `reloc::load_split_set_stream_no_init`:
  - code has no full RAM buffer: chunks are filled/relocated and sent to a
    4 KB-sector `flash_code_sink` at the final **Flash extent address**
    (`kAppStoreBase + extent + code_off`);
  - data buffer: fixed first-fit range in the slot's 64 KB library window;
  - resolve imports via `link_resolve()`: OS/supervisor exports first, then
    previously linked units, then the group itself; SCL patch `ext_first`
    enforces this order;
  - stream the **export table** after the code at a sector boundary:
    `{hash, address, name offset}` per export plus the names (no RAM copy);
  - write the header and initial globals (the code is already written by
    the sink);
  - add a directory entry `FK_LIBUNIT` with `reserved[0] = slot + 1`, window
    offset, constructor/destructor arrays, library file list, imported unit
    refs, build ID, and CRC;
  - print `linking libname-arm.lib for slot N in flash (...)`.

**Global fixed-VA unit (`FK_LIBSHARE`):**

- key = CRC/size of its library files, extents/generations of imported
  units, ISA/build ID, share flavor (`SHAR`), and **no slot**;
- if a matching `FK_LIBSHARE` exists anywhere in the store, reuse it;
- otherwise allocate `share_bytes` page-aligned (`share_va_alloc`, starting
  at `0x6F001000`, avoiding live `FK_LIBSHARE` entries). The initial data is
  staged in the 64 KB slot window when it fits, else in a `tmp_mem` PSRAM/SRAM
  block (the old 64 KB staging bound is gone);
- measure and stream the group once with the same streamed loader, with run
  addresses: code = new flash extent, data = fixed `share_va`, and
  `__unix_sys` resolved to the fixed `0x6F000000` word;
- store a page-aligned, zero-padded initial data template in the extent and
  a streamed export table with absolute fixed addresses; add `FK_LIBSHARE` with
  `reserved[0] = 0`, `share_va`, `share_bytes`, `has_lib_hdr`, constructor
  arrays, library/unit refs, build ID and CRC; print `linking ... as a shared
  fixed-VA library in flash (X KB code, Y B data at 0x6f...)`.

Both paths pin the entry for this exec and drop older stale copies of the
unit and anything linked against them; `share_busy` prevents removing a
fixed-VA unit while any active process references it.

### 4.4.2 Check space and allocate SRAM/PSRAM buffers for the app

- `reloc::measure_split_set_no_init()` computes exact code/data/exidx sizes
  for the app + per-app libraries from their `byte_source`s (no code copy).
  The streamed code has no `code_b ≤ code_top` staging bound any more.
- Allocate the process's SRAM blocks for `heap` and `main stack` (`proc_take_sram`).
- Allocate its PSRAM Cache Data globals block (`blk_alloc(s_cdata, data_mem)`)
  — evicting old cached apps if needed. If none: fallback.
- Allocate a Flash extent (`extent_alloc()`) for header (4 KB sector) + code
  (including alignment/exidx) + initial globals. If the store is full, evict
  oldest non-running cached apps, then library-file copies, then shared units
  (dropping a unit drops entries linked against it). If still no room:
  fallback.

### 4.4.3 Link the app and its per-app libraries for Flash addresses

`app_link_stream()` calls SCL's
`reloc::load_split_set_stream_no_init()`:

- sources: every per-app library `memory_byte_source`, then the app's FAT
  `byte_source` **last**;
- code: chunked fill/relocate through `opt.scratch`, 8-byte carry across
  chunk edges, emitted in ascending order through `flash_code_sink_write`
  to the **Flash extent code address** (`kAppStoreBase + extent + code_off`);
- data: PSRAM Cache Data block with its run address (writable sections and
  data relocations only); `.ARM.exidx` entries are sorted in `opt.exidx`
  caller scratch and streamed at the end of code;
- symbol resolution via `link_resolve` (same order as before):
  `__unix_sys`, OS/supervisor, shared units in Flash, group last;
- relocations applied by SCL while streaming:
  - ARM: SHT_REL, Thumb branches, exidx collection/sort;
  - RISC-V: SHT_RELA, PC-relative pairs (HI20/LO12), BRANCH/JAL/CALL,
    compressed branches/jumps; no relaxation;
- read `app_entry`, init/fini arrays and per-app constructor order from
  the returned modules (source-backed `reloc::sym`/`section_ranges`).

### 4.4.4 Write the Flash extent and directory entry

Build `flash_obj_hdr` for the app:

- name, ISA, file size/CRC32, build ID;
- `code_off` (after header sector), `code_bytes`, `data_off`, `data_bytes`;
- `data_blk` (PSRAM Cache Data offset), `data_bytes_mem`;
- `entry_off`, app init/fini offsets and counts;
- ARM unwind table offset/count;
- `unix_sys_off`, `has_unix_sys`;
- needs (`needs_stack`, `needs_heap`, `needs_thread_stack`);
- per-app library constructor/destructor arrays;
- `libfiles[]` (name, size, CRC) of per-app libraries;
- `slot` (`slot+1` if shared units are used, else 0), `nunits[]` refs;
- header CRC.

Then, inside one Flash transaction, the streamed sink has already written
the code sectors (the final partial code sector is flushed and padded); the
transaction then:

1. writes the header to the extent;
2. writes initial globals image (from the PSRAM Cache Data block) to the
   extent;
3. adds the `FK_APP` directory entry (`dir_add`) with old entries of the same
   name removed in the same directory write; frees old globals blocks;
4. prints:

   ```text
   caching NAME in flash (X KB code, Y KB globals, shared libraries of this slot)
   ```

Then `cache_setup()` fills runtime pointers and `proc_launch()` starts the
app from Flash XIP.

## 4.5 Fallback when the cache cannot be used

If `cache_lookup` returns -1, or `cache_start` returns 1, or `cache_build`
returns 1, `proc_spawn` continues with the classic loader in the PSRAM app
area (or SRAM pool if no PSRAM):

1. **`lib_scan`** finds libraries in the PSRAM app area (below the file).
2. Compute app + per-app library code/data sizes. The code must fit below
   `files_lo`; allocate the SRAM blocks for globals + heap and for the stack.
3. **Shared libraries:** without a usable store, the `.unix_share` marker
   is ignored and `lib_link_shared()` links all shared libraries as one
   per-slot group into the PSRAM app area after the app's code space, with
   globals in the slot's library window after the 528-byte `lib_hdr_t`.
   Code run address is the PSRAM address itself; fill constructors/unwind
   ranges into the header.
4. **`elf_load()` / `app_link()`** links the app + per-app libraries with
   `reloc::load_split_set_no_init` (code in the PSRAM gap, globals in the
   SRAM pool block), applies relocations, finds `app_entry`, sets
   `__unix_sys`, and initializes heap pointers.
5. Shrink the PSRAM gap to just the linked code (`p->code_blk = gap`) and the
   globals + heap block to what it holds. The raw ELF file is gone.
6. `proc_launch()` starts the process.

Without PSRAM or for `UNIX_CODE_IN_SRAM`, `elf_load()` instead uses
`reloc::load_no_init`, placing everything (code + globals + heap + stack)
inside the single SRAM pool block.

## 4.6 Cache lifetime and eviction

- **First exec of a new/changed app:** miss → link and write to Flash; later
  execs (including after reboot) are hits.
- **Changed app file / library file / OS build / shared unit:** key mismatch
  → old entry stale, dropped/relinked.
- **Store full:** evict oldest entries not in use: cached apps first, then
  library file copies, then units (and apps linked against dropped units).
- **Slot library window full:** evict the slot's oldest non-running unit and
  what was linked against it.
- **Concurrent same app:** only one instance can run from a cached entry
  (single globals block); a second exec falls back to PSRAM loading.
- **Flash writes:** `flash_txn_begin` / SRAM Flash writer `/ `flash_op`
  parks Core 1, disables interrupts on Core 0, erases/programs sectors, then
  restores QMI/XIP state; the directory entry is written last with its CRC.

## Codebase / docs involved

- Cache lookup/start/build:
  `tests/rp2350-unix-lite/main.cpp` (`cache_lookup`, `cache_start`,
  `cache_setup`, `cache_build`, `unit_get`, `app_link`, `elf_load`,
  `flash_store_init`, `build_id_compute`, `cache_evict_one`,
  `store_drop_cascade`).
- Flash store entries and writing: `tests/rp2350-unix-lite/main.cpp`
  (`flash_obj_hdr`, `flash_dir_ent`, `extent_alloc`, `dir_add`,
  `flash_write_bytes`), `tlb_smmu/src/ports/flash_rp2350.cpp`.
- Loader/relocations and split load: `docs/elf_combinations.md` §3.2–3.3,
  `docs/psram_flash_apps_design.md` §6, SCL patches
  `patches/SCL-shared-new/`.
- Library units/store/rules: `docs/libraries.md` (“Shared libraries”,
  “The store”, “Without the app store”, “Limits”).
- Config: `os_config.json` (`app_area_kb`, `lib_window_kb`,
  `app_store_base`, `app_store_mb`, `sram_pool_kb_*`).

# Step 5 — Create the process, run constructors/app, and exit

![Step 5 — proc_launch: native thread or guest task, constructors, main, exit/reap](execution_steps_figures/05_launch_run.svg){width=100%}


## 5.1 `proc_launch` prepares the slot

After the code and memory are ready (cached in Flash, loaded in PSRAM, or
loaded in SRAM), `proc_launch(slot, filename, nargs, args, is_guest_app, flen)`
starts the process.

### Slot metadata

It fills the process-table entry:

- `name` = the `.elf` file name;
- `pid` = next PID;
- command line: `unix_args_t` in the slot with `argv[0]` = file name, then
  the given arguments; `p->arg = &args`, passed to `app_entry`;
- `tty_ch = 0` — headless until the app first prints/reads terminal data;
- `is_guest = is_guest_app`;
- timestamps, `stop_req = false`, `exit_code = -999`, worker fields cleared,
  RX ring empty;
- `active = true`.

### Private address space

It calls:

```c
tlb_space_init (&p->space, p->name)
```

This gives the process its own `tlb_space_t`:

- a unique 16-bit **ASID** (1..65535; 0 is global SHM/kernel);
- an empty `tlb_space_t` with null L1 and VMA table pointers (each 2 KB table is allocated on demand from the PSRAM table pool; L1 has 256 entries and 1.5 KB payload, VMA table holds up to 85 VMAs);
- future virtual-memory mappings use this ASID.

If this fails, `elf_release(p)` frees everything already allocated and the
slot is marked inactive.

## 5.2 Native app path

When `is_guest_app == false`:

1. Build a µOS++ `thread` object with:
   - entry function `proc_trampoline`;
   - argument `p`;
   - stack = `p->stack_lo`, size = `p->stack_sz` (the main stack at the top
     of the process's SRAM pool block).
2. Bind the thread to the process's TLB address space:

   ```c
   tlb_uos_bind_thread (p->th[0], &p->space);
   ```

   `tlb_port_current_space()` uses this bind during faults to know which
   ASID/page tables to use.
3. Set `p->ready = true` and call `kick_other_cpu()` — send a possibly
   cross-core wakeup so the thread can run on whichever core is idle
   (unpinned `AFF=0+1`).
4. Return to the shell; the app runs in the background as a thread, while
   the shell prints its `started [pid=... arch=... asid=...]` line.

### Native `proc_trampoline`

When µOS++ schedules the app thread on either core:

1. Wait until `p->ready` is true (the loader/launcher has bound the address
   space).
2. Mark this core as seen (`seen_cpu`), call `cpu_sync_i()` to synchronize
   the instruction stream before jumping into freshly loaded/SRAM code.
3. Compute the entry address:

   ```c
   entry_addr = p->code_base + p->entry_off;
   entry = (upic_entry_fn)(entry_addr | ENTRY_ISA_BIT);
   ```

   `ENTRY_ISA_BIT` is 1 on ARM (Thumb `app_entry`), 0 on RISC-V.
4. If it is an `.ELF` app:
   - `lib_run_init(p)` — run the libraries' `.init_array` constructors in
     dependency order (shared units first, then per-app libraries);
   - `elf_run_init(p)` — run the app's own global constructors.
5. Call:

   ```c
   int rc = entry (&g_unix_api, p->arg);
   ```

   - `app_entry` comes from libunix `crt0`; it calls
     `main (argc, argv)` with the arguments from `p->arg`;
   - `__unix_sys` was already set to `&g_unix_api` in the app's globals
     (during `elf_load` or `cache_setup`), so libunix functions
     (`printf`, `mmap`, `sys_*`) work even inside constructors.
6. On return from `main`/`app_entry`:
   - `elf_run_fini(p)` — run the app's `atexit` list and `.fini_array`
     destructors in reverse;
   - `lib_run_fini(p)` — run the libraries' destructors in reverse order;
   - on native `.ELF` with the µOS++ API, `uos_proc_end(p)` stops/joins any
     µOS++ threads/timers the app left (e.g. `uosapi-arm.elf`);
   - record `seen_cpu`, `exit_code = rc`, `t_run1`, memory barrier,
     `p->done = true`.

The `exit()` call of libc (`__unix_exit`) does the same destructor/µOS++
cleanup directly if the app calls `exit(code)` instead of returning from
`main`.

## 5.3 Guest app path

When `is_guest_app == true` (other ISA):

### First guest switches Core 1

`proc_launch` calls `core1_enter_guest()`:

1. Take Core 1 out of µOS++ scheduling:
   `os::rtos::scheduler::cpu_online(1, false)`.
2. Wait until Core 1 reaches its idle thread; the launcher may be running on
   Core 1, so it yields until it runs on Core 0.
3. Copy the guest supervisor (`rv_sup.bin` or `arm_sup.bin`) from the OS
   image into SRAM at `GUEST_SUP_BASE` and clear the shared mailbox
   (`GUEST_BRIDGE`, at `0x2007F000`).
4. Write `ARCHSEL = ARCHSEL_GUEST` (`0x2` for RISC-V guest on ARM root; `0x1`
   for ARM guest on RISC-V root) so Core 1 will boot in the other ISA.
5. Reset and launch Core 1 through the RP2350 bootrom launch handshake
   (`launch_core1_raw`); wait for `GUEST_BRIDGE->sup_alive == GUEST_SUP_MAGIC`.
6. Set `g_core1_is_guest = true`, `g_guest_switches++`, and print:

   ```text
   [hetero] Core 1 switched: ARM Cortex-M33 -> Hazard3 RV32 (ARCHSEL=0x2)
   ```

The switch happens only for the first guest; later guests reuse the same
Core 1 supervisor. While any guest exists, Core 1 runs the guest supervisor
and Core 0 runs all native µOS++ threads plus the shell.

### Fill the mailbox task slot

For this process, `proc_launch` allocates a free mailbox task ID
(`p->guest_task`, independent of the process slot index) and fills
`GUEST_BRIDGE->tasks[p->guest_task]` (`rv_task_slot_t`):

- `code_addr = p->code_base` (Flash XIP, PSRAM, SRAM, or code-arena span);
- `entry_off = p->entry_off`;
- `arg = p->arg` (command line in the slot);
- `stack_top = p->stack_lo + p->stack_sz`;
- `heap_lo`, `heap_hi` (the heap range in the SRAM pool block);
- `init_base`/`init_count`, `fini_base`/`fini_count` (app constructors);
- `lib_hdr`, `lib_code` (the library header and linked-library code, if any);
- on the RISC-V root, ARM guest unwind `.exidx` base/count for `arm_sup`;
- `stop_req = 0`, `exit_code = 0`, `state = RV_TASK_IDLE`.

Then it increments `g_guest_active_count`, issues a memory barrier, and
writes:

```c
rt->cmd = 1u;
```

This wakes the supervisor's cooperative task scheduler.

### Guest supervisor execution (Core 1)

The guest supervisor (`rv_sup` or `arm_sup`) owns a cooperative round-robin
scheduler with up to `guest_max_tasks` (6) slots, one per process slot index.

For a new task it runs:

1. libraries' `.init_array` constructors, then the app's `.init_array`;
2. `entry (&api_table, arg)` (`app_entry` → `main`), with `__unix_sys`
   pointing to the supervisor's API table for that ISA;
3. on exit: `atexit`/`.fini_array` destructors (app, then libraries' in
   reverse), store `exit_code`, state `RV_TASK_DONE`.

Differences from a native app:

- **Single thread only:** `thread_create` returns `-1` in guests.
- **Cooperative scheduling:** a guest gives up Core 1 only when it calls
  `yield`, `sleep`, or a blocking terminal read. Long loops must yield so
  other guests and the supervisor run.
- **OS calls through mailbox:** `printf`, `malloc`, `mmap`, file I/O, SHM,
  atomics, `should_stop`, etc. are requests in the mailbox at `0x2007F000`,
  serviced by Core 0's `guest_proxy_func` thread.
- **VRAM faults through mailbox:** the guest supervisor traps the virtual
  memory window in its ISA, emulates the instruction partially and asks
  Core 0's `libtlb_smmu` (via RPC: `RV_RPC_VMEM_READ/WRITE/AMO/LR/SC`) to
  resolve/page-in/copy; `vread`/`vwrite` bulk copies also go via RPC.
- **Growing heap:** the guest heap starts as `heap_lo..heap_hi` in its
  SRAM pool block; when `malloc` finds no room, the supervisor asks Core 0
  for another region (`RV_RPC_HEAP_GROW`, up to 4), freed when the
  process ends.
- **C/C++ runtime:** in the supervisor for guests (in `rv_sup`/`arm_sup`,
  partly in Flash/SRAM), running on Core 1 — not a round trip to Core 0.

### Core 0 guest proxy

The OS creates a permanent `guest-proxy` thread on Core 0 (4 KB stack,
unpinned) which:

- harvests completed guest tasks: when `GUEST_BRIDGE->tasks[i].state ==
  RV_TASK_DONE`, copies `exit_code` into `s_procs[i]`, sets `t_run1` and
  `p->done = true` so `wait`/`ps`/`kill` see it;
- processes up to 16 mailbox RPCs per burst, then yields so native Core 0
  apps share CPU;
- handles all guest syscalls/VRAM requests listed above.

## 5.4 When the app exits or is killed

### Native process

- Returning from `main` → `app_entry` → `proc_trampoline` sets
  `p->done = true`, `exit_code = rc`.
- `wait`, `ps`/`free`, `kill`, or the next `exec`/`spawn` calls
  `proc_reap_finished()` → `proc_reap_slot(slot)`:
  - waits for second thread/worker if requested and frees its 4 KB stack
    block;
  - releases the dynamic terminal channel: `proc_release_tty()` sends the
    mux close frame (`C<ch>[K:]<exit>`) and frees channel number;
  - unbinds the main thread (`tlb_uos_unbind_thread`), deletes the thread
    object;
  - destroys the TLB address space (`tlb_space_destroy` → unmap pages, free
    swap slots, flush its ASID, mark space free);
  - `elf_release(p)`: unregister unwind tables, free PSRAM `code_blk` if
    code was loaded there (cached Flash code has no block), free heap-growth
    regions and the SRAM pool block (`p->blk`), free `tstack`;
  - marks the slot inactive.
  - A cached app's PSRAM globals block is **not** freed by `elf_release`;
    it belongs to the cache entry and is reused on the next cache hit.

### Guest process

- Supervisor sets task state `RV_TASK_DONE` with `exit_code`.
- Core 0 `guest_proxy_func` harvests it into `p->done`.
- `proc_reap_slot(slot)`:
  - releases terminal channel;
  - `tlb_space_destroy(&p->space)`;
  - `elf_release(p)`;
  - resets `GUEST_BRIDGE->tasks[p->guest_task]` to `RV_TASK_IDLE`, clears `stop_req` and frees the guest task ID;
  - decrements `g_guest_active_count`;
  - if it was the **last guest**, `core1_leave_guest()`:
    - sets `sup_halt_req`, waits for supervisor to halt in SRAM;
    - relaunches Core 1 native (`relaunch_core1_native()`);
    - sets `cpu_online(1, true)` + IPI so Core 1 rejoins µOS++ SMP;
    - prints `[hetero] Core 1 restored: ... SMP`.

### `kill`

`kill <pid|name|all>` sets `s_procs[i].stop_req = true` and (for a guest)
`GUEST_BRIDGE->tasks[i].stop_req = 1`. The app is expected to check
`sys_should_stop()` and return cleanly; the shell waits, then reaps it with
the `killed` marker in the terminal close frame. Staying in a tight loop
without checking `should_stop()` can make `kill` wait.

## 5.5 One-line end-to-end summary

```text
Flash (kernel/app store/FAT32 .elf/.lib)
  → exec reads ELF into PSRAM app area
  → validates ELF + ISA + UNIX_APP_NEEDS
  → lib_scan discovers libraries, groups shared/per-app/cycles
  → cache_lookup / cache_build links for Flash (XIP), writes extent+directory
     (or fallback: links in PSRAM, globals+heap+stack in SRAM pool)
  → proc_launch creates ASID space, starts native thread or guest Core 1 task
  → constructors → app_entry/main → syscalls/VRAM traps
  → return/exit → destructors → reap frees pool/address space; cache remains
```

## Codebase / docs involved

- Process launch/trampoline, native/guest paths:
  `tests/rp2350-unix-lite/main.cpp` (`proc_launch`, `proc_trampoline`,
  `core1_enter_guest`, `core1_leave_guest`, `guest_proxy_func`,
  `proc_reap_slot`, `proc_reap_finished`, `app_unix_exit`,
  `elf_run_init`/`fini`, `lib_run_init`/`fini`).
- Guest supervisor task flow and exports:
  `tests/rp2350-unix-lite/rv_sup/`, `tests/rp2350-unix-mixt/arm_sup/`,
  `tests/rp2350-unix-mixt/shared/guest_bridge.h`, `docs/elf_combinations.md`
  §§4.3–4.4.
- Native µOS++ threads and TCP:
  `tlb_smmu/src/ports/rp2350_uos_smp.cpp`,
  `rp2350_uos_smp_rv.cpp`, `tlb_uos_bind_thread`,
  `tlb_uos_unbind_thread`.
- Address space lifecycle/soft-MMU:
  `tlb_smmu/src/tlb_core.c` (`tlb_space_init`, `tlb_space_destroy`),
  `tlb_smmu/include/tlb_smmu/tlb_smmu.h`, `docs/TLB-SMMU*.md`.
- `app_entry`/`crt0`/libunix and ABI:
  `tests/rp2350-unix-lite/unix_abi.h`, `tests/rp2350-unix-lite/libunix/`.
- Running/cleanup semantics: `docs/libraries.md` (“Running”),
  `docs/elf_combinations.md` §3.4 and §5, `README.md` §7.3.

# Step 6 — Kill, hangs, and recovery

![Step 6 — kill, cooperative stop, reap, timeouts and recovery](execution_steps_figures/06_kill_recovery.svg){width=100%}


## 6.1 How `kill` works

Syntax:

```text
kill <pid|name|all> [pid2|name2 ...]
```

- `all`, `ALL`, or `*` selects every active process.
- A number matches the process PID.
- A name matches case-insensitively, with or without `.elf`
  (`kill hello-arm` matches `hello-arm.elf`).
- Several targets can be given at once; all are signalled **simultaneously**
  so they stop in parallel.

`kill` does **not** forcibly stop an instruction stream. It sets cooperative
flags:

```c
s_procs[i].stop_req = true;
if (s_procs[i].is_guest)
  GUEST_BRIDGE->tasks[i].stop_req = 1u;
```

- **Native app:** sees it through `sys_should_stop()` (reads
  `p->stop_req`).
- **Guest app:** sees it through its own `sys_should_stop()` (reads the
  mailbox task's `stop_req`); the supervisor scheduler also wakes a sleeping
  guest early when `stop_req` is set.

Then `kill` loops, sleeping 5 ms per iteration, until every target's
`p->done` is true. After about **3 s** (`waited == 3000u`) it prints:

```text
kill: still waiting for [pid=...] name (guest)
```

and, if a guest is running, dumps the guest bridge state
(`guest_bridge_dump("kill")`: `sup_alive`, halt flags, fault info, RPC
request/ack sequence, task states). It keeps waiting; there is no forced
kill timeout.

## 6.2 What reaping a killed process does

Once all targets are done, `kill` calls `proc_reap_slot(i, &cmask, true)`
with `killed = true`:

- **Native/guest terminal:** `proc_release_tty(p, rc, killed)` sends the mux
  close frame with a `K:` prefix: `C<ch>K:0x<exit>...`; the window closes
  with a killed marker and the channel number is freed.
- **Guest:** destroys address space, `elf_release` frees pool/code/unwind,
  resets mailbox task to `RV_TASK_IDLE`, decrements guest count, and if it
  was the last guest calls `core1_leave_guest()` to restore Core 1 to native
  µOS++ SMP.
- **Native:** waits for any second worker thread and frees its stack block,
  unbinds/deletes main thread, destroys address space (unmap pages/free
  swap slots/flush ASID), `elf_release` frees pool block and PSRAM code
  block (if loaded in PSRAM), frees heap-growth regions and thread stack.
- Prints:

  ```text
  killed [pid=... cpus=0+1 asid=...] name (exit 0x...)
  ```

## 6.3 `wait` and Ctrl-C

`wait` sleeps in 5 ms steps (also calling `tlb_uos_flush_core1_fault()`)
until no process remains active. Completed processes are reaped with a
`done [...]` line (`D` not killed). While `wait` runs it polls UART0
directly for **Ctrl-C (0x03)**; on Ctrl-C it sets `stop_req` on every active
process/guest and prints:

```text
^C (stopping waited apps...)
```

then keeps waiting until they end. (`wait` reading UART directly means
keyboard input for app windows is lost during `wait`.)

## 6.4 Hangs: what can block and what happens

### An app that never checks `should_stop()`

`kill` only sets flags. A native app in a tight loop that never calls
`sys_should_stop()` (and does not yield/sleep) keeps running; `kill` waits
and prints the “still waiting” line after 3 s forever. Recovery:

- press the board reset / reflash/reset via SWD (`shell.sh` includes the
  OpenOCD rescue reset), or
- if the app is a guest that yields, the guest supervisor will schedule it
  but it only stops when the app checks `should_stop()` or returns.

### A stuck guest versus Core 1

Guests are cooperative on Core 1:

- a guest that never yields/sleeps/blocks holds Core 1; other guests and the
  supervisor loop do not run;
- the supervisor's flash-park handshake needs the supervisor loop. If it
  does not reach the loop in time, the Core 0 flash transaction prints
  `flash park timed out` and gives up the write (the app load then falls
  back to the usual PSRAM/SRAM loader);
- `guest_bridge_dump` (printed by `kill` after 3 s, or by
  `flash_parked`/wait timeouts) shows task states, `stop_req`, exit codes,
  last fault (`bad_mcause`, `bad_mepc`, `bad_va`, `bad_insn`), and whether
  the RPC request/ack is stuck.

### Flash write / XIP-off hangs

Writing Flash disables XIP while the writer runs from SRAM and parks Core 1:

- **Guest Core 1:** Core 0 sets `sup_halt_req`; waits up to 500 ms for
  `sup_halted`. On timeout: dumps guest bridge, clears request, abandons
  the write (falls back to loading without caching).
- **Native Core 1:** takes Core 1 offline (`cpu_online(1,false)`), waits up
  to 40 ms for it to reach idle, then asks it to park in SRAM; waits up to
  5000 ms for ack; on timeout releases it and returns failure.
- **Unpark:** waits up to 1000 ms for Core 1 to clear the halt/park marker
  before continuing.

So a stuck guest can prevent a new Flash cache build, but the system should
still load the app via the non-cached path rather than corrupting Flash.

### Faults, exceptions, `exit()`

- **Guest uncaught exception / `std::terminate`:** ends only that guest
  task (exit `-1`), not the OS; supervisor/OS prints `[guest] fatal: ...`
  or supervisor fault info.
- **Guest bad fault:** supervisor records `bad_mcause`/`bad_mepc`/`bad_va`/
  `bad_insn`; `guest_bridge_dump` / `[guest] WARNING` on Core 1 restore
  reports it.
- **Native app fault:** `libtlb_smmu` handler resolves or calls the fault
  hook/panic; an uncaught native exception ends the app thread (not the
  kernel) through the C++ runtime.
- **Opt-in code-VMEM faults (`CODE_ARENA_PAGES > 0`, i.e. `code_arena_kb >
  0`):** ARM UsageFault calls `tlb_usagefault_hook(frame)`, which runs
  `code_vmem_fault()` on the faulting PC, retries the same PC after page-in
  and clears UNDEFINSTR; RISC-V `tlb_code_fault_rv(pc, mcause)` is called
  from `tlb_emulate_rv.c` before the data-SMMU emulator for mcause 2/3.
  `tlb_mpu_install` enables `SHCSR.USGFAULTENA` on every ARM core so an app
  migrated to Core 1 is caught too. The same hooks page in `UNIX_CODE_PAGED`
  apps' RX pages from Flash through 4 KB SRAM staging (PSRAM fallback), while
  `codetest` probes the path directly; with `code_arena_kb = 0` (arena off),
  `codetest` prints disabled.
- **`exit(code)` in app:** libc's `__unix_exit` → `app_unix_exit` runs
  destructors/libraries cleanup and sets `done`, same as returning from
  `main`.

### Reboot recovery

If a process is truly stuck and SWD/board reset is required:

- OpenOCD rescue reset (`set RESCUE 1`) re-enters the RP2350 boot ROM even
  if RISC-V was running; `shell.sh` does this as its first flashing step.
- The SD card FAT32 files/apps/libs remain; the Flash app store entries
  (cached apps/units/data) persist across reboot; globals/heap/stack and
  process table are rebuilt at boot.
- The Flash writer skips writes if it cannot park Core 1; it does not write
  blind while Core 1 may still be fetching from XIP.

## 6.5 Quick recovery checklist

1. `ps` — see active processes/CPU/ASID.
2. `kill <pid|name>` or `kill all` — set stop request and wait; watch for
   `killed ...` lines.
3. If waiting: check for `kill: still waiting ...` and `[guest] ...` dump;
   the app may need to call `sys_should_stop()` or yield.
4. `wait` — reap completed apps; Ctrl-C in `wait` signals all.
5. If frozen/reboot needed: reset/flash via OpenOCD rescue reset
   (`shell.sh --root ...`), or hardware reset; then rerun. The app store
   and SD files are intact.

## Codebase / docs involved

- `kill`, `wait`, reap, guest proxy, halt/park:
  `tests/rp2350-unix-lite/main.cpp` (`cmd_kill`, `cmd_wait`,
  `proc_reap_slot`, `proc_reap_finished`, `guest_bridge_dump`,
  `flash_park_core1`, `flash_unpark_core1`, `core1_leave_guest`).
- Cooperative stop in apps/guests: `sys_should_stop` in
  `tests/rp2350-unix-lite/main.cpp`, guest `rv_sup/rv_sup.c` and
  `arm_sup/arm_sup.c` (`stop_req`, sleep wakeup), supervisor halt loops
  (`sup_halt_req`/`sup_halted`).
- Guest supervisor bridge/mailbox layout:
  `tests/rp2350-unix-lite/rv_sup/rv_bridge.h`,
  `tests/rp2350-unix-mixt/shared/guest_bridge.h`.
- Flash transaction/park behavior: `docs/psram_flash_apps_design.md` §6,
  `tlb_smmu/src/ports/flash_rp2350.cpp`.
- Code-VMEM fault hooks/config: `tests/rp2350-unix-lite/main.cpp`
  (`tlb_usagefault_hook`, `tlb_code_fault_rv`, `cmd_codetest`),
  `tlb_smmu/src/tlb_emulate_rv.c`, `tlb_smmu/include/tlb_smmu/code_vmem.h`,
  `tlb_smmu/code_vmem.c`, `code-vmem-smmu.md` §11.
- App exit/cleanup and `kill` shell semantics: `README.md` §7.3,
  `docs/elf_combinations.md`, `docs/libraries.md` (“Running”, limits).

# Chapter 7 — How apps and shared libraries must be constructed (configuration, build, link, deploy)

![Build and link model for apps and shared libraries](execution_steps_figures/07_build_app_lib.svg){width=100%}

## 7.1 The one-minute model

Both an **app** (`.elf`) and a **library** (`.lib`) are:

- built as **ELF relocatable objects** (`gcc -r`, `ET_REL`), not fully
  linked executables;
- compiled for one ISA (ARM Cortex-M33 or Hazard3 RISC-V) and one ABI;
- placed on the SD card's **FAT32 root** (or embedded in the firmware with
  `--app` / `--all` / `--apps`, which writes them to the card at boot);
- linked and relocated **by the OS at `exec` time** (SCL `scl::reloc`).

The difference is only in the starting point and symbols:

| | App `name-arm.elf` / `name-riscv.elf` | Library `name-arm.lib` / `name-riscv.lib` |
|---|---|---|
| Entry | `main(argc, argv)` via libunix `crt0` / `app_entry` | no `main`, **no crt0** |
| Exports | its own globals (a library may import them → per-app library) | its own source globals only (libunix/libgcc symbols localized) |
| Imports | OS/supervisor + libraries | OS/supervisor + libraries (or app) |
| Discovered | chosen by user `exec NAME` | found automatically by `lib_scan` from app imports |
| Shared? | one process instance | per-slot `FK_LIBUNIT`, global fixed-VA `FK_LIBSHARE` if `.unix_share` and deps marked, or per-app if it imports app |
| Layout script | `tests/rp2350-unix-lite/apps/app_elf.ld` | same (`app_elf.ld`; or `app_elf_eh.ld` with RISC-V exceptions) |

An app uses a library by just calling its functions or using its data: there
is **no header/library manifest**; the OS sees undefined symbols and finds
the first `.lib` on the card that defines them.

## 7.2 Files, names and deployment

- App file names: `name-arm.elf` / `name-riscv.elf` (max 63 characters,
  FAT32 long name, root folder). The OS reads `e_machine`, not the name.
- Library file names: `name-arm.lib` / `name-riscv.lib` (max 63 chars,
  root folder).
- Put them on the card by:
  - `./shell.sh --push path/name-arm.elf` (one-time upload over UART; limit
    216 KB (221,184 B) because `rx` borrows an SRAM pool block);
  - `./shell.sh --root arm --app path/name-arm.elf` (embed in firmware, on
    card every boot; repeatable; libraries up to 1 MB built this way);
  - `./shell.sh --root arm --all` / `--apps "..."` for the project's built-ins;
  - or add a source to `BUILTIN_APPS` in `cmake/guest-apps.cmake` and rebuild.
- Tools come only from `xpacks/.bin` (`xpm install`):
  `arm-none-eabi-gcc/g++/objcopy/nm`, `riscv-none-elf-gcc/g++/objcopy/nm`.
- Build libunix first (the Makefiles do it):
  `make -C tests/rp2350-unix-lite/libunix` → `build-arm/` and `build-rv/`.

## 7.3 App configuration (source rules)

A normal C/C++ program:

```c
#include "unix.h"

int main (int argc, char** argv)
{
  printf ("hello %s argc=%d\n", argv[0], argc);
  return 0;
}
```

Rules:

- `#include "unix.h"` gives `printf`, strings, `malloc`/`new`, `mmap`,
  `sys_*`, `sys_should_stop()`, etc.
- **Globals and statics are allowed** (`.data`/`.bss` live in the process's
  SRAM pool block or PSRAM Cache Data block for cached apps). Big dynamic
  buffers should use `mmap`/`sys_vmalloc` (VRAM), not globals.
- **No thread-local storage** (`thread_local`, `__thread`): the loader has
  no TLS.
- **No direct newlib/C library**: apps are `-ffreestanding -nostdlib`;
  `libunix` is linked in, and the C/C++ runtime (`new`/`delete`, C++
  exceptions/RTTI) comes from what runs the app (OS for native; `arm_sup`
  or `rv_sup` for guests).
- **Threads:** a native app can create one `sys_thread_create` worker
  (4 KB stack from the pool when called) plus native ARM µOS++ API threads;
  a **guest app has no threads** (`sys_thread_create` returns -1). Portable
  apps must handle the guest case.
- **Cooperative stop:** check `sys_should_stop()` in long loops/periodic
  work so `kill`/Ctrl-C can stop the app.
- **Application ABI:** `crt0` provides `app_entry(sys, arg)` calling
  `main(argc, argv)`; `__unix_sys` is filled by the loader/supervisor at
  start, so constructors can print/call OS.
- **Portable ISAs:** same source builds for both with `#ifdef __riscv` for
  small differences; ARM has hardware FPU; RISC-V floats use libgcc.
- **Memory needs** (optional, once, at file scope):

  ```c
  #include "unix.h"
  UNIX_APP_NEEDS (.stack = 8192, .heap = 32768, .thread_stack = 2048);
  ```

  Fields default from `os_config.json` (stack 16 KB, heap 8 KB,
  thread stack 4 KB). It writes a 28-byte `unix_needs_t` version-2 record in section
  `.unix_needs` (magic/version checked by `exec`). `exec` rounds to 32 B and
  caps stacks at 64 KB.
  - `.flags = UNIX_CODE_IN_SRAM` asks for the whole app in one SRAM pool
    block: no libraries, no Flash cache, must fit one pool block.
  - Native ARM heaps can grow from the pool then the 1 MB PSRAM heap area;
    RISC-V native heaps grow from the SRAM pool only; guest heaps grow
    through Core 0 (`RV_RPC_HEAP_GROW`) from the same areas.

## 7.4 App build flags (`tests/rp2350-unix-mixt/elf-app.mk`)

All app Makefiles include `../elf-app.mk`:

```make
include ../elf-app.mk

all: myapp-arm.elf myapp-riscv.elf

myapp-arm.elf: myapp.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

myapp-riscv.elf: myapp.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full
```

What each flag group means:

**Common (`ELF_COMMON`):**

- `-Os` — small code (cached apps stream from FAT into flash; fallback RAM
  loads still fit the 256 KB PSRAM app-area code part);
- `-ffreestanding -nostdlib` — no libc/startup files; libunix supplies
  `printf`, memory/string, OS calls;
- `-fno-pic` — plain code; the loader applies absolute/PC-relative
  relocations and builds no GOT/PLT;
- `-I$(LIBUNIX)` — `unix.h` headers;
- `-r -Wl,--force-group-allocation -T$(SDK)/apps/app_elf.ld` — partial
  link (`ET_REL`); `app_elf.ld` merges C/C++ sections so loader sees at
  most 64 sections; `--force-group-allocation` merges COMDAT groups too.

**ARM (`ARM_FLAGS`):**

```text
-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 -mlong-calls
```

- hard float, matching OS/library ABI (single-precision FPU);
- `-mlong-calls` makes every call reach any 32-bit address (Flash/PSRAM/
  SRAM may be far apart).

**RISC-V (`RV_FLAGS`):**

```text
-march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32
-mcmodel=medany -mno-relax -msmall-data-limit=0
-fno-asynchronous-unwind-tables -fno-unwind-tables
```

- `ilp32` soft-float (Hazard3 has no FPU; floats via libgcc);
- `medany` PC-relative `auipc` pairs reach the whole range;
- `-mno-relax` loader does not relax, so nothing may move;
- `-msmall-data-limit=0` no `gp`-relative small data (apps do not own `gp`);
- no unwind tables unless C++ exceptions (then special flags below).

**Language:**

- C: `-std=gnu11` (`C_FLAGS`).
- C++ without exceptions: `-std=gnu++20 -fno-exceptions -fno-rtti
  -fno-threadsafe-statics -fno-use-cxa-atexit` (`CXX_FLAGS`).
- C++ with exceptions & RTTI: `-std=gnu++20 -fexceptions -frtti`
  (`EH_FLAGS`). On RISC-V additionally:
  - use `app_elf_eh.ld` instead of `app_elf.ld` (keeps `.eh_frame` and
    `.gcc_except_table`);
  - link `crtbegin-rv.o` first and `crtend-rv.o` last from
    `libunix/build-rv/` so crtbegin's constructor registers the module's
    DWARF frame tables with the unwinder.

**Link inputs:**

| ISA | App links |
|---|---|
| ARM | `$(LIBUNIX)/build-arm/crt0-arm.o`, `libunix-arm.a`, `libgcc-app-arm.a` (`ARM_LIBS`) — libgcc without unwinder (OS has it) |
| RISC-V | `$(LIBUNIX)/build-rv/crt0-rv.o`, `libunix-rv.a`, `-lgcc` (`RV_LIBS`) |

**After link:** `objcopy --strip-unneeded -R .comment -R .ARM.attributes`
(RISC-V: `-R .riscv.attributes`) removes what loader does not use (unused
symbols/notes). Output remains a relocatable `.elf` (do not link to an
executable address; do not use `-fPIC`/GOT/PLT).

## 7.5 Shared library configuration and build

A library is built almost the same, but:

1. **No `crt0`** (no `main`), so link only `libunix` + `libgcc-app`:
   - ARM: `$(LIBUNIX)/build-arm/libunix-arm.a
     $(LIBUNIX)/build-arm/libgcc-app-arm.a`;
   - RISC-V: `$(LIBUNIX)/build-rv/libunix-rv.a
     $(LIBUNIX)/build-rv/libgcc-app-rv.a` (no `-lgcc` unwinder).
2. **Localize libunix/libgcc symbols** before creating the `.lib`, so the
   library exports only the globals its own sources define:
   - generate `loc-arm.txt` / `loc-riscv.txt` with
     `nm -g --defined-only` over those archives;
   - strip with `--strip-unneeded -R .comment -R .ARM.attributes`
     (`-R .riscv.attributes` on RV) and
     `--localize-symbols=loc-<isa>.txt`
     (RISC-V: also `--localize-symbol=__dso_handle` for `crtbegin-rv.o`).

Template (`tests/rp2350-unix-mixt/libs/Makefile`):

```make
ROOT ?= ../../..
include ../elf-app.mk

ARM_LIB_LIBS = $(LIBUNIX)/build-arm/libunix-arm.a $(LIBUNIX)/build-arm/libgcc-app-arm.a
RV_LIB_LIBS  = $(LIBUNIX)/build-rv/libunix-rv.a $(LIBUNIX)/build-rv/libgcc-app-rv.a
ARM_LIB_STRIP = $(ARM_STRIP) --localize-symbols=loc-arm.txt
RV_LIB_STRIP  = $(RV_STRIP) --localize-symbols=loc-riscv.txt --localize-symbol=__dso_handle

loc-arm.txt: libunix
	$(XPACKS_BIN)/arm-none-eabi-nm -g --defined-only $(ARM_LIB_LIBS) 2>/dev/null \
	  | awk 'NF == 3 { print $$3 }' | sort -u > $@
loc-riscv.txt: libunix
	$(XPACKS_BIN)/riscv-none-elf-nm -g --defined-only $(RV_LIB_LIBS) 2>/dev/null \
	  | awk 'NF == 3 { print $$3 }' | sort -u > $@

x-arm.lib: x.c libunix loc-arm.txt
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_LIB_STRIP) $@.full $@
	rm -f $@.full

x-riscv.lib: x.c libunix loc-riscv.txt
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIB_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_LIB_STRIP) $@.full $@
	rm -f $@.full
```

C++ library: use `$(ARM_CXX)`/`$(RV_CXX)` with `$(CXX_FLAGS)` (or
`$(EH_FLAGS)`/`$(RV_EH_FLAGS)` for exceptions). RISC-V exceptions build:
`$(RV_CXX) $(RV_EH_FLAGS) $(LIBUNIX)/build-rv/crtbegin-rv.o x.cpp
$(RV_LIB_LIBS) $(LIBUNIX)/build-rv/crtend-rv.o -o x-riscv.lib.full`, then
strip with `--localize-symbols=loc-riscv.txt --localize-symbol=__dso_handle`.

### Library rules and limits

- **Exports / imports:** every defined global is an export; every undefined
  global is an import. Keep helper functions `static` so they do not pollute
  the export table.
- **No `main`, no crt0, no TLS**, and no `-lm` in a library: use the OS/libm
  for native apps; guests must get `m-arm.lib` / `m-riscv.lib` (the `m`
  library exports only `sinf`, `cosf`, `logf`, `sqrtf`, `log`, with private
  `errno`).
- **Symbols** are looked up in this order: `__unix_sys`, OS/guest supervisor
  exports, shared units already in Flash, the library group being linked
  (app last). A module's own definitions are never looked up for its own
  imports.
- **Same symbol in two libraries:** first file in SD directory order wins;
  keep exports distinct.
- **Imports from the app:** a library that imports a global defined by the
  app (not by OS/another library) is **per-app**, and so is every library
  that depends on it; it is linked with that app. Others are **shared**,
  linked once per process slot into a Flash unit.
- **Cycles:** mutually importing libraries become one **unit** and are
  linked/stored together; units are ordered dependency-first.
- **Size limits:**
  - per-slot shared library globals of a slot fit **64 KB** PSRAM library
    window (minus 528-byte `lib_hdr_t`); fixed-VA initial data uses that
    staging window when it fits, else a temporary PSRAM/SRAM block (runtime
    data pages live at fixed VAs in `0x6F000000`–`0x6FEFFFFF`);
  - app + per-app library code and each unit's code stream to a flash
    extent (patch 0007) and are limited by the 12 MB app store, not by the
    256 KB PSRAM code part (only the fallback uses that part);
  - library file size built into image (`--app`/`--all`) up to **1 MB**
    (linked from Flash copy); `--push` limited to **216 KB** (221,184 B);
  - root library files of one ISA are listed dynamically (no fixed
    24-file cap); at most 15 libraries per app (`kMaxLibs` 16); `libc-arm.lib` is 215,408 B (~210 KB) file / 122 KB
    linked code; `libc-riscv.lib` is 560,692 B (~548 KB) file.
- **Constructors/destructors:** `.init_array`/`.fini_array` allowed;
  libraries' constructors run before app's in dependency order, and
  destructors after app's in reverse. Each process gets fresh global state
  (per-slot globals copied from the extent; fixed-VA globals mapped from the
  template CoW).

## 7.6 Verification before deploying

After building, check with the xpacks tools:

```sh
cd tests/rp2350-unix-mixt
xpacks/.bin/arm-none-eabi-readelf -h x-arm.elf    # Type: REL, Machine: ARM
xpacks/.bin/riscv-none-elf-readelf -h x-riscv.elf # Type: REL, Machine: RISC-V
xpacks/.bin/arm-none-eabi-nm x-arm.lib            # T/D/B exports, U imports
xpacks/.bin/arm-none-eabi-size x-arm.elf          # code/data size
```

Then deploy and run:

```sh
# one-time upload (fits 216 KB pool block)
./shell.sh --push tests/rp2350-unix-mixt/x-arm.elf
# or embed in firmware (also works for large libs up to 1 MB):
./shell.sh --root arm --app tests/rp2350-unix-mixt/x-arm.elf
./shell.sh --root arm --app tests/rp2350-unix-mixt/x-arm.lib
# then at the shell:
rp2350-arm:/# exec x-arm.elf arg1 arg2
```

Common build/link errors:

- `not a relocatable object (build it with -r)` — missing `-r`;
- `unresolved import: ...` — symbol not in OS/supervisor or any `.lib` on
  card;
- `an import the OS does not export` — using a newlib/libc function instead
  of libunix (or `libc-*.lib` if using newlib library);
- `branch out of range` — ARM missing `-mlong-calls`;
- `unsupported relocation type` / `bad section` — wrong `-march`, missing
  `-mno-relax`, or section script wrong;
- `needs N bytes of code/SRAM` — file/linked code/globals exceeds PSRAM code
  part, pool block, Cache Data block, or slot library window.

## 7.7 Linker scripts in detail — app, library, and app + libraries

![Linker script app_elf.ld: section merging, code/data arenas, and app+libs linking](execution_steps_figures/08_linker_layout.svg){width=100%}

### Why an app or library has a linker script at all

An app is not linked to a final load address on the PC. It is built with a
**partial link** (`gcc/g++ -r`) into an ELF relocatable object (`ET_REL`),
then the OS loader places it at an address only known at `exec` (PSRAM app
area, Flash extent, or SRAM pool). The linker script does **not** give
addresses for app/library output: there is no `MEMORY` block and no fixed
load address. Its job is to **merge and order sections** so:

1. SCL's `scl::reloc` sees at most **64 sections** per module
   (`MAX_SECTIONS`). C++ normally creates one section + relocation section +
   COMDAT group per inline function, vtable and template instantiation
   (e.g. 60 sections for a small C++ app); merging brings it to ~14.
2. The required startup sections are kept in the right order:
   `.text.app_entry` first, `.init_array`/`.fini_array` sorted, `.data`,
   `.bss`.
3. ISA-specific sections are handled: ARM `.ARM.extab`/`.ARM.exidx`;
   RISC-V small-data sections merged into normal `.rodata`/`.data`/`.bss`;
   `.eh_frame` discarded for normal builds or kept for RISC-V exceptions.
4. The loader can split **code** (read-only/exec) from **data** (writable)
   into two arenas.

The linker command is always:

```text
gcc/g++ ... -r -Wl,--force-group-allocation -T tests/rp2350-unix-lite/apps/app_elf.ld ...
```

`--force-group-allocation` dissolves C++ COMDAT groups so the script's
`*(.text .text.*)` etc. can collect their contents.

### The common script `tests/rp2350-unix-lite/apps/app_elf.ld`

```ld
SECTIONS {
    .text : {
        *(.text.app_entry)        /* crt0: app_entry at the start */
        *(.text .text.*)
    }
    .rodata : {
        *(.rodata .rodata.*)
        *(.srodata .srodata.*)    /* RISC-V small read-only data */
    }
    .ARM.extab : {
        *(.ARM.extab .ARM.extab.*)
    }
    .ARM.exidx : {
        *(.ARM.exidx .ARM.exidx.*)
    }
    .init_array : {
        KEEP(*(SORT(.init_array.*)))  /* constructors, priority order */
        KEEP(*(.init_array))
    }
    .fini_array : {
        KEEP(*(SORT(.fini_array.*)))  /* destructors */
        KEEP(*(.fini_array))
    }
    .data : {
        *(.data .data.*)
        *(.sdata .sdata.*)        /* RISC-V small data */
    }
    .bss : {
        *(.bss .bss.*)
        *(.sbss .sbss.*)          /* RISC-V small bss */
        *(COMMON)
    }
    /DISCARD/ : {
        *(.eh_frame)              /* no RISC-V/EH frame tables here */
    }
}
```

Notes on each part:

| Script part | Why |
|---|---|
| `.text.app_entry` first | libunix `crt0.o` defines `app_entry`; keeping it first makes the entry easy to find/order; the app still has `app_entry` symbol checked by loader |
| `.text` / `.rodata` | executable code and constants; grouped into the code arena |
| `.ARM.extab` / `.ARM.exidx` | ARM exception tables; loader merges/sorts all `.ARM.exidx` sections into one table at end of code and registers it |
| `KEEP(...init_array/fini_array...)` | constructors/destructors from the app, libunix, libgcc and C++ runtime are not garbage-collected; `SORT(.init_array.*)` preserves priority suffixes |
| `.data` / `.bss` + small data | writable globals; `.data` has an initial image copied at load, `.bss` is zeroed (not stored in flash/extent) |
| `*(COMMON)` | old-style common symbols merged into `.bss` |
| `/DISCARD/ .eh_frame` | normal apps have no unwinder tables; this keeps the object small; exceptions build uses `app_elf_eh.ld` instead |

### The exception script `apps/app_elf_eh.ld` (RISC-V C++ with exceptions)

Same as above, except:

- `.gcc_except_table` is merged into `.rodata` (constants);
- `.eh_frame` is **kept** (`KEEP(*(.eh_frame))`);
- ARM sections are not present.

RISC-V unwinding uses DWARF `.eh_frame` tables. Each module registers its
own tables with the unwinder (the RISC-V root OS, or `rv_sup` on the ARM
root). Build with `crtbegin-rv.o` first and `crtend-rv.o` last; crtbegin's
constructor calls `__register_frame_info`, crtend places the zero terminator.

### Same script for an app, a library, and app + libraries

- **App**: `crt0.o` + libunix + libgcc + app sources, `-r -T app_elf.ld`.
  Output `name-arm.elf` / `name-riscv.elf` has `app_entry` and `main`.
- **Library**: `-r -T app_elf.ld` with **no `crt0.o`**; links libunix + libgcc
  (app versions without unwinder) into the library, then localizes
  libunix/libgcc symbols so only the library's own globals are exports.
  Output `name-arm.lib` / `name-riscv.lib` has no `app_entry`/`main`.
- **App + libraries at `exec`**: the `.lib` files are not linked at build
  time. At `exec` the loader links them **together** using SCL's streamed
  `measure_split_set_no_init` / `load_split_set_stream_no_init` on the
  cache path, or `load_split_set_no_init` for fallback RAM loads (or
  `app_link`):
  - per-app libraries first, **app last** in one module set;
  - each module is placed into the same two arenas:
    - **code arena**: `.text` + `.rodata` (+ ARM unwind or RV `.eh_frame`)
      of all modules, aligned sequentially; the cache path streams each
      chunk to a run-address sink (Flash extent XIP) with no full RAM code
      buffer, while the fallback places into PSRAM;
    - **data arena**: `.data` initial images + zeroed `.bss` of all modules;
      run address is the PSRAM Cache Data globals block (cached app), the
      SRAM pool block (uncached), the slot's 64 KB PSRAM library window for
      per-slot units, or fixed VRAM VAs (`share_va` from `0x6F001000`) for
      global fixed-VA `.unix_share` units.
  - SCL reads each module's sections, copies `SHF_ALLOC` sections, zeroes
    `.bss`, rewrites addresses with relocations (ARM `SHT_REL` /
    RISC-V `SHT_RELA`) and resolves undefined symbols:
    1. `__unix_sys` (API table pointer word),
    2. OS exports (native) or guest supervisor exports (`arm_sup`/`rv_sup`),
    3. shared unit export tables in Flash (per-slot or global fixed-VA),
    4. the group being linked (per-app libraries, then app last).
  - shared libraries are a separate module set (one **unit** per slot, maybe
    a cycle grouped together, or one global `FK_LIBSHARE` unit for marked
    self-contained dependencies): their code goes to their own Flash extent,
    followed by an **export table** (`{hash,address,name offset}×N` + names);
    per-slot initial globals go into their slot library window range, while
    fixed-VA unit data is stored as a page-aligned template and mapped
    privately at `share_va` in each process's `tlb_space_t`.

### Concrete example: `cb-arm.elf` with `cbk` (per-app) and `shc` (shared)

Suppose:

- `cb-arm.elf` exports `app_cb` / `app_tag` and imports `shc_value`;
- library `cbk-arm.lib` imports `app_cb` / `app_tag` (defined by the app) and
  `shc_value` (defined by `shc`);
- library `shc-arm.lib` is imported by both `cb` and `cbk`.

Then:

```text
link-time (PC):
  cb-arm.elf  = -r -T app_elf.ld  main + crt0 + libunix + libgcc   -> ET_REL
  cbk-arm.lib = -r -T app_elf.ld  cbk.c + libunix + libgcc (no crt0)
  shc-arm.lib = -r -T app_elf.ld  shc.c + libunix + libgcc (no crt0)

exec-time (OS loader):
  lib_scan:
    app imports shc_value -> finds shc-arm.lib
    shc-arm.lib imports: none from app -> SHARED
    cbk-arm.lib: imports app_cb/app_tag -> app_dep -> PER-APP
  link groups:
    global fixed-VA unit [shc-arm.lib]  (marked .unix_share)
                                  code -> FK_LIBSHARE extent (Flash)
                                  data template -> page-aligned in extent; run data at share_va 0x6f001000
                                  export table -> after code in Flash (fixed addresses)
    app group [cbk-arm.lib, cb-arm.elf]  (app last)
                                  code -> app FK_APP extent / PSRAM app gap
                                  .data/.bss -> app PSRAM Cache Data block
                                  stack/heap -> SRAM pool block
  relocations:
    cbk calls app_cb / app_tag -> resolved inside app group (app defines them)
    shc calls/imports            -> resolved via OS or unit export table
```

### Section placement summary

```text
ET_REL section      Placement in runtime arenas
------------------  ----------------------------------------------
.text               code arena (Flash XIP / PSRAM / SRAM)
.rodata             code arena (read-only)
.ARM.extab/.exidx   code arena (loader merges/sorts exidx at end)
.eh_frame (RV EH)   code arena (kept by app_elf_eh.ld)
.init_array         data arena (run before app_entry)
.fini_array         data arena (run after app_entry, reverse)
.data               data arena (initial bytes copied from extent/pool/file)
.bss                data arena (zeroed, no initial storage)
symbols/relocs      consumed by loader at exec (not needed after relocation)
```

### Checking a built object

```sh
cd tests/rp2350-unix-mixt
xpacks/.bin/arm-none-eabi-readelf -S myapp-arm.elf   # merged sections, <= 64
xpacks/.bin/arm-none-eabi-readelf -h myapp-arm.elf   # ET_REL, EM_ARM
xpacks/.bin/riscv-none-elf-readelf -h mylib-riscv.lib # ET_REL, EM_RISCV
xpacks/.bin/arm-none-eabi-nm myapp-arm.elf           # app_entry imported? present
```

If the loader reports `not a relocatable object`, `-r` or `app_elf.ld` was
missing; if `too many sections`, the script/`--force-group-allocation` was
not used; if a section is absent after load, it was discarded (e.g.
`.eh_frame` without `app_elf_eh.ld`).

## Codebase / docs involved

- Build flags and Makefile helpers: `tests/rp2350-unix-mixt/elf-app.mk`,
  `tests/rp2350-unix-mixt/oper/Makefile`, `tests/rp2350-unix-mixt/libs/Makefile`.
- App guide and library guide: `docs/new_app.md`, `docs/libraries.md`,
  `docs/elf_combinations.md` §§3, 6.
- Linker scripts: `tests/rp2350-unix-lite/apps/app_elf.ld`,
  `apps/app_elf_eh.ld`.
- ABI/needs/macros: `tests/rp2350-unix-lite/unix_abi.h`,
  `tests/rp2350-unix-lite/libunix/unix.h`, `libunix/Makefile`,
  `libunix/crt0.c`, `libunix/sys.c`.
- OS symbol resolution/loader limits: `tests/rp2350-unix-lite/main.cpp`
  (`lib_scan`, `link_resolve`, `app_link`, `elf_load`, `elf_split_bytes`,
  `cache_build`), `os_config.json`.
- Firmware embedding/deployment: `shell.sh`, `cmake/guest-apps.cmake`,
  `cmake/seed-apps.py`.

# Observation — Why `scl::reloc` and not `scl::static` (or other SCL loaders)?

SCL has several loaders: `dynamic-nolib`, `dynamic-newlib`, `static`,
`overlay`, `reloc`, and XIP adapters. Here “static” means **`scl::static`**,
SCL’s loader for PIC/ET_DYN shared objects — not ordinary static linking.

The project chose **`scl::reloc`** because the project needs relocatable-object
loading, while `scl::static` and the dynamic loaders assume a different model.

## What the project needs

1. **Code placed into different memories at runtime**
   - Flash app store (XIP);
   - PSRAM app area;
   - SRAM pool;
   - library code in Flash or PSRAM;
   - **code run address may differ from the temporary RAM link buffer**
     (`load_split_no_init`).
2. **Two ISAs and four run modes:** ARM native, RISC-V native, ARM guest on
   RISC-V root, RISC-V guest on ARM root — ARM `SHT_REL` and RISC-V
   `SHT_RELA`.
3. **Shared OS with dynamic concurrent apps (up to `MAX_PROC_SLOTS = 16`, `max_procs` optional cap default 0)** — each app resolves its own
   imports in its own arena; the kernel must not be patched per app; each
   process has its own globals, heap, stack, ASID.
4. **Libraries found from symbols** — no manifest; app→lib, lib→lib,
   lib→app callbacks; cycles grouped into units; shared libraries run from
   Flash with fresh globals per process; per-app libraries linked with the
   app.
5. **Constructors must not run in the shell thread** — the loader runs on
   Core 0, but constructors must run in the app’s own thread (native) or on
   Core 1 (guest), where the process heap/ASID/API table exist. Therefore
   load-without-running-constructors is required (`load_no_init`).
6. **No hardware MMU / no `ld.so`** — one physical address space; code placed
   once at a known address can be plain non-PIC code.

## Why `scl::reloc` fits

`scl::reloc` loads **ET_REL relocatable objects** (`gcc -r`), what a normal
`gcc`/`g++` partial link produces:

| Requirement | How `scl::reloc` handles it |
|---|---|
| Arbitrary run address | caller gives arena buffer + run address; loader places sections and applies absolute/PC-relative relocations |
| Split code/data | project patches add `load_split_no_init` / `load_split_set_no_init`; streamed patch 0007 adds `measure_split_set_no_init` / `load_split_set_stream_no_init` — code to a flash run-address sink, globals to RAM |
| Flash XIP cache | streams code/exports into a Flash extent (or links into RAM buffer on fallback), runs there |
| PSRAM/SRAM fallback | links into PSRAM app-area gap or SRAM pool block |
| Custom symbol source | caller supplies resolver: OS export table, `arm_sup`/`rv_sup` export table, shared unit export tables, app/library group |
| Libraries and cycles | `load_split_set_no_init` loads a set of modules together, resolving imports between them |
| Multi-process | loader keeps no global state; explicit `scl_loader_lock/unlock` |
| No constructors during load | `load_no_init` / `load_split_no_init` defer constructors; app thread/supervisor runs them |
| ARM + RISC-V | project added RISC-V relocation applier (patch 0003) |
| No GOT/PLT overhead | after relocation, code is plain code; no per-call trampoline or `r10` GOT register switching |
| No packer/host tool | app file is directly the compiler’s relocatable `.ELF` |

Project extensions to `reloc`:

- `0001` `load_no_init`, `section_ranges`;
- `0002` `module::used`;
- `0003` RISC-V `EM_RISCV`/`SHT_RELA`;
- `0004` split code/data with separate run addresses;
- `0005` module groups (libraries/cycles);
- `0006` `ext_first` symbol lookup order;
- plus a common-ELF-reader fix for Thumb `JUMP24`.

## Why not `scl::static`?

### 1. `scl::static` expects PIC `.so`/ET_DYN objects

SCL’s static loader is a **PIC shared-object static patcher**: it expects
`-fPIC -shared` `.so` files with `.dynsym`, `.dynstr`, `.hash`, `.rel.dyn`
and GOT entries; copies load segments to a fixed buffer; patches the
library’s GOT/`.rel.dyn`; and patches the **host firmware’s**
GOT/`.rel.dyn`.

That is not this project’s format: an app is a normal `gcc -r` ET_REL module.

### 2. The two toolchains here do not support that model well

From the project’s loader evaluation (`docs/cpp_apps_design.md` §4):

- **ARM:** `-fPIC -shared` fails for C++ with exceptions:
  `R_ARM_REL32 against _ZTIi ... can not be used when making a shared
  object`;
- **RISC-V toolchain here:** no `-shared` or `-pie` support in this setup.

So the PIC/dynamic/static path could not build the required C++ apps on both
ISAs.

### 3. `scl::static` patches the main firmware’s GOT

`scl::static` assumes one main program and patches its GOT to point at
loaded libraries. Here the “main program” is the OS/kernel shared by all
apps; multiple apps run concurrently in different process slots, each with
its own imports, globals, ASID and library set. Patching the kernel’s GOT
per app is impossible/unsafe. `scl::reloc` resolves each app’s imports
**inside the app’s own arena** via the runner’s export table — no mutation
of the OS.

### 4. It needs a hosted runtime (`std::vector` / `std::string`)

The static loader uses C++ containers/dynamic allocation; on this bare-metal
OS with a small controlled SRAM pool and guest supervisors this is
undesirable. `scl::reloc` is lean and uses caller-provided buffers and lock
hooks.

### 5. Guest apps cannot be handled that way

For a guest app:

- Core 0 loads the ELF (ARM or RISC-V) **before** Core 1 is switched;
- constructors must run on Core 1 under `arm_sup`/`rv_sup`, not in the
  loader;
- symbol resolution uses the guest supervisor export table.

`scl::reloc`’s caller-provided resolver + `load_no_init` fits this
naturally. A static/PIC loader that patches the main image/GOT or runs
constructors at load time does not.

### 6. `scl::static` loads libraries, not programs

The project needs a complete program model: `main(argc, argv)`, `crt0`,
libunix, per-process heap/stack, threads/guests. SCL itself only loads
modules; the project supplies the program side in `libunix` (`crt0.c`,
`printf`, `mmap`, syscalls). With `reloc`, an app is just an ET_REL
containing `app_entry` + `main`; the same loader handles the app and its
libraries.

## Trade-off

Using `scl::reloc` means:

- **cost:** the app must be relocatable (`.ELF`), up to 64 sections, built
  with the special flags (`-fno-pic`, ARM `-mlong-calls`, RISC-V
  `-mno-relax`, etc.), and linked/relocated at `exec` (first cache miss
  costs Flash writes; no relocation is needed on a cache hit);
- **benefit:** no GOT/PLT, direct code, arbitrary placement in
  Flash/PSRAM/SRAM, two ISAs, guest apps, multi-process, symbol-resolved
  libraries, shared library units, cycles, and per-process globals — all
  with a small, patchable loader.

In short: **`scl::static` is built for one main PIC firmware plus PIC `.so`
libraries with GOT patching; this project needs a loader that can place
ordinary relocatable code at a run-time-chosen address (Flash XIP, PSRAM,
SRAM), resolve symbols per app/guest against custom OS/supervisor export
tables, load multiple modules with cycles, and defer constructors to the
app’s own thread/core. `scl::reloc` is the loader whose design matches those
needs with the fewest modifications.**

