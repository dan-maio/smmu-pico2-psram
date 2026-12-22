---
title: "C and C++ apps as ELF objects: the loader and the C++ runtime (design)"
subtitle: "SCL scl::reloc, app_elf linking, EHABI/DWARF exceptions and native/guest runtime rules"
date: "22 December 2026"
---

# 1. What this is

Every app of RP2350-UnixMixt is an **`.ELF` file**: the compiler's
relocatable object (`gcc -r`), placed and linked by the OS when it runs
(`exec`), with SCL's `scl::reloc`. An app is written as a normal C or C++
program (`main (argc, argv)`, `printf`, global objects, `new`, exceptions)
with the small C library **libunix**. This note describes how that works:
the file, the loader, the slot, the C++ runtime, the guest case and the
memory it costs. How to write and build an app step by step is in
`new_app.md`; the four ARM / RISC-V cases side by side, and the limits, in
`elf_combinations.md`.

The current tree (`micro-os-tlb-smmu-code-reloc-dyn`) also carries the
code-VMEM implementation: portable `tlb_smmu/code_vmem.c` core, host test
`tests/code-vmem/` (191 checks), `code_arena_kb` in `os_config.json`
(current `512`; `0` disables the arena/runtime), runtime hooks, `codetest` and `code` (when
`CODE_ARENA_PAGES > 0`) and the Flash-backed persistent `UNIX_CODE_PAGED`
path for native and guest apps (`tests/rp2350-unix-mixt/paged/`:
page-separated `paged.c` and normal libunix `paged_main.c`, persistent
`FK_APP` Flash extent with per-page CRC manifests, SRAM staging, LRU
eviction/refill, cached `code_base` reuse, guest `RV_RPC_CODE_FAULT` and
PSRAM `Cache Data` globals), plus OS-decided dynamic process admission up
to `MAX_PROC_SLOTS = 16`. With arena off (`0`) the non-paged placements
below are unchanged; the current tree enables `512` for paged/overlay
testing. Level-2A overlays (`UNIX_CODE_OVERLAY`, `.overlay_pages`,
`sys_overlay_load`, `RV_RPC_OVERLAY_LOAD = 31`, `code_vmem_remap_pages`) add
a fixed overlay window and per-overlay Flash entries; see `code-vmem-smmu.md`
§3.1.3.1/§11.

**State (18 December 2026):**

| | ARM root | RISC-V root |
|---|---|---|
| ARM C apps | native | guests on Core 1 (`arm_sup`) |
| RISC-V C apps | guests on Core 1 (`rv_sup`) | native |
| ARM C++ apps (globals, `new`, exceptions, RTTI) | native, runtime in the OS | guests, runtime in `arm_sup` |
| RISC-V C++ apps (globals, `new`, exceptions, RTTI) | guests, runtime in `rv_sup` (Section 7.3) | native, runtime in the OS (Section 7.3) |
| Board | `--all` at 512 KB arena with four paged fixtures: boot self-test 348 pass / 0 fail / 1 skipped | `--all` at 512 KB arena: 341–342 pass / 0 fail / 3–4 skipped with four paged fixtures and **351 pass / 0 fail / 4 skipped** with all ten paged+overlay fixtures (arena off: 321 pass / 0 fail / 4 skipped) |

Numbers marked *measured* come from the code or from builds with the
project's compilers (`xpacks/.bin`).

# 2. Goal and constraints

**Goal:** apps written in ordinary C and C++, with
- global variables, and global objects with constructors and destructors;
- `new` and `delete`;
- virtual functions;
- exceptions and RTTI;
- `main (argc, argv)` and `printf`.

**Constraints:**

1. **No packer and no host tool.** The app file is what the compiler and
   linker produce. All the work is done at `exec`, by code in the OS.
2. **The app's data lives in its block of the SRAM pool**, next to its code without PSRAM.
3. **The C++ runtime is in the system, once:** `operator new` / `delete`,
   the `__cxa_*` functions and the unwinder. Apps import them by name; they
   do not carry them.
4. **One file runs on both roots:** natively on the root of its ISA, as a
   guest on Core 1 of the other.

# 3. The picture

![An .ELF app from the compiler to its first instruction](figures/elf-load.svg){width=100%}

The ELF object *is* the format: it already holds the section sizes, the
symbol names and the relocations. The file itself is not kept as a runtime
image: code and globals are placed (streamed to flash on the cache path;
placed in PSRAM/SRAM on fallback), and the source file remains on SD or in
the flash cache as a source for later links.

# 4. The loader: SCL's `scl::reloc`

SCL (`https://github.com/dan-maio/SCL-shared-new`) is a source-only C++
library of ELF loaders for Cortex-M, built as INTERFACE CMake targets like
µOS++. `scripts/clone-deps.sh` clones it, with its `common-elf-reader`
submodule (`--recurse-submodules`), into `build/xpacks/@dan-maio/`, and
applies the patches of `patches/` that are not yet on the local branch
(`tlb-smmu-local`, matched by subject).

What `scl::reloc` does, and why it fits:

| `scl::reloc` | Here |
|---|---|
| loads an `ET_REL` object into a RAM arena the caller gives | the arena is the process's block of the SRAM pool (and its PSRAM app-area block for the code) |
| copies only the `SHF_ALLOC` sections; `.bss` is zeroed, not stored | data goes into the pool block |
| resolves undefined symbols through a resolver the caller gives | the OS's (or `arm_sup`'s) export table |
| applies the relocations; no GOT, no PLT | the app's code is plain code after loading |
| sorts the `.ARM.exidx` sections into one table and registers it (`dl_exidx_register`) | exceptions |
| keeps no global state of its own; calls `scl_loader_lock` / `unlock` (recursive) | dynamic processes up to `MAX_PROC_SLOTS = 16`, 2 cores |

The patches:

| Patch | What |
|---|---|
| `SCL-shared-new/0001` | `reloc::load_no_init()` (load without running the constructors) and `reloc::section_ranges()` (where `.init_array` / `.fini_array` are) |
| `SCL-shared-new/0002` | `module::used` is the real end of what the loader put in the arena: alignment padding and the sorted `.ARM.exidx` table included (the heap began on top of that table before) |
| `SCL-shared-new/0003` | RISC-V (RV32) relocatable objects: `EM_RISCV`, `SHT_RELA`, the RISC-V applier (`include/reloc/riscv-reloc.hpp`; Section 10) |
| `SCL-shared-new/0004` | `reloc::load_split_no_init()`: the code (sections that are not writable, the sorted `.ARM.exidx`) to one area and the globals to another, each with a buffer and a run address (the address the code is linked for may differ from where it is written: for flash later). `module::code_run`, `data_run`, `data_used`, `exidx_base`, `exidx_count` |
| `SCL-shared-new/0005` | `reloc::load_split_set_no_init()`: a group of modules (an app's libraries) loaded together into one code area and one data area, resolving each other's symbols, cycles included (`libraries.md`) |
| `SCL-shared-new/0006` | `ext_first` resolution order for `load_split_set_no_init()` (caller's OS/units before the group) |
| `SCL-shared-new/0007` | `reloc::measure_split_set_no_init()` and `load_split_set_stream_no_init()`: `byte_source` inputs, exact layout without copying, chunked relocation to a run-address sink (flash sensor), streamed exports and sorted `.ARM.exidx`; `MAX_SECTIONS` 64 |
| `elf32_read_parse-new/0001` | `R_ARM_THM_JUMP24` to a Thumb function is a plain branch (GCC emits it for tail calls); the check was inverted |

**Constructors are not run by the loader** (`load_no_init`): the loading
thread is the shell, so `operator new` in a constructor would not know its
process, and a guest's constructors are code of the other ISA. They run in
the app's own thread, or on Core 1 (Section 6).

**Why `scl::reloc`, and not SCL's other loaders** (each tried with the
project's compilers):
- `-fPIC -shared`: ARM C++ with exceptions does not link (`R_ARM_REL32
  against _ZTIi ... can not be used when making a shared object`); the
  RISC-V GCC here has no `-shared` or `-pie`;
- a linked executable must resolve every import at link time;
- `scl::static` needs `std::vector` / `std::string` and patches main's GOT.

SCL loads libraries, not programs: the program part (`main`, `argc` /
`argv`, the C library) is on the app side, in libunix.

### 4.1 The streamed split-set API and its limits

Patch 0007 adds `measure_split_set_no_init()` and
`load_split_set_stream_no_init()`. Sources are `loader::byte_source`s;
`measure` computes exact code/data/exidx bytes without copying;
`load` fills/relocates one scratch-sized chunk at a time and hands code to
`stream_sink` in strictly ascending, contiguous run addresses, appending
the sorted `.ARM.exidx` at the end. `module::source` preserves access to
ELF symbols/sections without keeping the whole image in RAM.

Limits: SCL remains freestanding (no heap), `MAX_SECTIONS = 64`,
`MAX_SET = 16` modules (app + at most 15 libraries). The sink cannot
scatter, reorder or overwrite emitted code. `stream_options.scratch` must
be ≥32 B, `exidx` scratch ≥8 B per entry (4-byte aligned), and writable
sections still need a RAM `area`. Sorting exidx is in RAM. The caller must
keep sources alive for later symbol/section queries, register/unregister
unwind tables, run constructors (`section_ranges`), and commit or roll
back the flash transaction; the loader also does not write store metadata.
Inputs must implement random-access `read_at`; SCL has no I/O cache (the OS
supplies the FAT sector-cached source or flash memory source). Existing
non-PIC `ET_REL` and relocation restrictions remain; `load_split_set_no_init`
and `load_no_init` are unchanged for fallback RAM loads. Streaming removes
whole-code RAM staging, not globals/heap/stacks/workspace, and no dedicated
board timing benchmark for streamed loads is recorded yet.

# 5. The app file

An app is a relocatable ELF object, made by the normal compiler with `-r`
(partial link). `tests/rp2350-unix-mixt/elf-app.mk` holds the tools and the
flags of both ISAs; `cmake/guest-apps.cmake` (`app_elf()`) builds the
built-in apps the same way.

| | ARM | RISC-V |
|---|---|---|
| CPU flags | `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 -mlong-calls` | `-march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 -mcmodel=medany -mno-relax -msmall-data-limit=0` |
| common | `-Os -ffreestanding -fno-pic -nostdlib`, `-r -Wl,--force-group-allocation -T apps/app_elf.ld` | same, plus `-fno-asynchronous-unwind-tables -fno-unwind-tables` |
| libraries | libunix-arm (`crt0.o`, `libunix-arm.a`, `libgcc-app-arm.a`) | libunix-rv (`crt0.o`, `libunix-rv.a`), the toolchain's `-lgcc` (soft float) |
| after the link | `objcopy --strip-unneeded -R .comment -R .ARM.attributes` | same |
| file | `myapp-arm.elf` | `myapp-riscv.elf` |

- **`-mlong-calls`** (ARM): a call to an imported function goes through a
  literal word (`R_ARM_ABS32`), so it reaches any address.
- **`-mno-relax`** (RISC-V): the loader does not shrink code like a linker.
- **The 64-section limit.** SCL keeps at most 64 sections per module
  (`MAX_SECTIONS`). C++ makes a section, a relocation section and a group
  for each inline function and vtable (CPPDEMO as plain `-r`: 60).
  `--force-group-allocation` dissolves the groups and `apps/app_elf.ld`
  merges the sections into a few (14 for CPPDEMO, whatever the app's size).
  The script also puts RISC-V's small-data sections into `.data` / `.bss` /
  `.rodata` (apps do not own `gp`) and drops `.eh_frame`.
- **Stripping** removes the symbols no relocation names. The loader needs
  the rest: the imports, `app_entry`, and the symbols the relocations use.

## 5.1 libunix (`tests/rp2350-unix-lite/libunix/`)

- `crt0.c` defines `app_entry (const unix_api_t* sys, uint32_t arg)`, the
  symbol the loader looks for. It keeps `sys` in `__unix_sys` and calls
  `main (argc, argv)` with the block `arg` points to. The return value of
  `main` is the exit code.
- `stdio.c` (`printf` and family), `string.c`, `sys.c`: the OS calls, under
  POSIX names where there is one (`getpid`, `usleep`, `sleep`,
  `sched_yield`, `sched_getcpu`, `mmap`, `munmap`, `mprotect`), the others
  as `sys_*`.
- It calls the OS only through the `sys` table, so it **imports nothing**:
  a C app is an `.ELF` with no undefined symbols, and runs anywhere.
- `%f` is computed in `float`: `double` would pull about 4 KB of libgcc
  into every app that prints a float. A half rounds up (`%.0f` of 2.5 gives
  3; glibc gives 2).
- `libgcc-app-arm.a` is libgcc without its ARM unwinder (`unwind-arm.o`,
  `libunwind.o`, `pr-support.o`, `unwind-c.o`): the system has one and
  exports it, so the app does not carry a second copy (CPPEH would be 17 KB
  instead of 7.6 KB).
- Built by `make` in its folder (`build-arm/`, `build-rv/`, for the
  standalone Makefiles) and by CMake (`build/<root>/apps/libunix-arm/`, `libunix-rv/`).

## 5.2 `argc` / `argv`

`exec NAME a b c` puts `NAME a b c` into the slot (`proc_slot_t::args`, a
`unix_args_t` of `unix_abi.h`: `argc`, `argv[9]`, 128 bytes of strings) and
passes its address as `arg`. At most 8 words and 128 bytes: the rest is
cut, with a warning. `spawn` passes only the name.

## 5.3 Sizes (measured)

| App | File | Placed |
|---|---|---|
| `oper-arm.elf` / `oper-riscv.elf` | 4,808 / 20,976 B | 3,068 / 7,940 B |
| `tpc-arm.elf` / `tpc-riscv.elf` | 6,888 / 24,048 B | 3,336 / 8,912 B |
| `mat-arm.elf` / `mat-riscv.elf` | 9,060 / 29,740 B | 5,464 / 10,880 B |
| `cppdemo-arm.elf` | 6,268 B | 3,000 B |
| `cppeh-arm.elf` | 7,608 B | 3,592 B |
| `quiet-riscv.elf` (no `printf`) | 3,752 B | 848 B |

A RISC-V file is 3 to 4 times its placed size: the toolchain's libgcc was
built with relaxation, so every branch in its soft-float routines carries a
relocation and a local symbol, which stripping must keep. Every RISC-V app
that prints carries libgcc's soft float (about 7 KB placed) for `printf`'s
`%f`.

# 6. Loading, step by step (`proc_spawn`, `elf_load`)

1. **Read** the file: with PSRAM, into the largest free gap of the PSRAM
   app area (512 KB at `0x11080000`, a table of up to 96 used blocks
   (`app_area_blocks`), first fit), reserved while the app loads. Without PSRAM, into the largest
   free block of the SRAM pool, which becomes the process's block. The
   cache path streams the file from FAT; the fallback seed
   (`seed-apps.py --max`) allows the app store size, `rx` / `tx` borrow the
   pool's largest free block and `xfer.py` stops above 216 KB (221,184 B).
   Anything not starting with `\x7fELF` is refused (`is not an .ELF app`).
2. **Native or guest:** `e_machine` 40 (ARM) or 243 (RISC-V). Of the root's
   ISA the app runs natively, else as a guest on Core 1. Any other value is
   refused.
3. **Make room:** the file is moved to the end of the area (4-byte
   aligned). With PSRAM, `elf_split_bytes` gives the code (sections that
   are not writable, plus the sorted `.ARM.exidx`), which must stay below
   the file. The app's needs come from its `.unix_needs` section
   (`elf_needs`, `UNIX_APP_NEEDS`; the defaults otherwise). On the PSRAM
   fallback path, two pool blocks are taken: globals + heap, and the main
   stack (`dynamic_design.md` §10); on the cache path globals are in PSRAM
   `Cache Data` and heap + main stack are separate pool blocks. Without PSRAM,
   `elf_placed_bytes` adds up everything; it must stay below the file, and
   placed + heap + main stack must fit in the block.
4. **Load:** on the flash-cache path,
   `reloc::load_split_set_stream_no_init()` streams code directly into the
   flash extent from a FAT `byte_source` and places only writable sections
   in the PSRAM `Cache Data` block. The fallback
   `reloc::load_split_no_init()` places the code from the start of the gap
   and the globals from the start of the pool block (without PSRAM,
   `reloc::load_no_init()` places everything in the pool block). It zeroes
   `.bss`, resolves the imports and applies the relocations (ARM `SHT_REL` or RISC-V `SHT_RELA`: either root loads either
   kind, it is data work). The resolver (Section 7):
   - native ARM app on the ARM root: the OS's export table;
   - ARM guest on the RISC-V root: `arm_sup`'s export table;
   - native RISC-V app on the RISC-V root: the OS's export table (the same
     runtime, with the frame-table functions; Section 7.3);
   - RISC-V guest on the ARM root: `rv_sup`'s export table;
   - every app: also the exports of its libraries (`libraries.md`).
5. **Record**, while the file is still there (`reloc::sym` reads its
   symbol table): `app_entry`, the `.init_array` / `.fini_array` ranges,
   the heap (from the end of what was placed to the main stack: the
   declared or default heap), `p->code_base` (where the code runs) and `p->code_blk`
   (its app-area block: the gap shrinks to the code; without PSRAM the pool
   block shrinks to placed + heap + stack; the blocks are freed, and the
   unwind table unregistered, when the process is reaped).
   libunix's `__unix_sys` is set now (the OS's table, or the supervisor's
   for a guest), so a constructor may already call `printf`.
6. **Run:**
   - native: the process thread (`proc_trampoline`) runs the constructors,
     `app_entry`, then the destructors (the `atexit` list, then
     `.fini_array`, both in reverse);
   - ARM guest: Core 0 fills the task slot of the mailbox (code, entry,
     argument block, stack, heap, `.init_array` / `.fini_array`, the unwind
     table) and Core 1's `arm_sup` does the same in `arm_task_run`;
   - RISC-V guest on the ARM root: Core 0 fills the task slot the same way
     and `rv_sup` runs the constructors, `app_entry`, then the `atexit`
     list and the destructors (`rv_task_run`).
   - With libraries, their constructors run first and their destructors
     last (the slot's `lib_hdr_t`).
7. **End:** every block of the process goes back to the pool whole, so a
   leak in an app cannot leak the system. The unwind table is unregistered
   when the process is reaped.

# 7. The C++ runtime and what is exported

## 7.1 The parts

| Part | How |
|---|---|
| `malloc`, `free`, `calloc`, `realloc`, `new`, `delete` (all forms) | a first-fit heap per slot: blocks of `[8-byte header | payload]`, free neighbours merge while searching |
| `operator new` out of memory | the app thread ends with `-1` (`fatal: out of memory in operator new`); the `nothrow` forms return null |
| global constructors / destructors | `.init_array` before `app_entry`; `__aeabi_atexit`, `__cxa_atexit`, `atexit` (dynamic list from the process heap; no fixed 16-entry table) and `.fini_array` after, in reverse |
| function-local statics | `__cxa_guard_acquire` / `release` / `abort` |
| `__cxa_pure_virtual`, `__cxa_deleted_virtual` | the app thread ends with `-1` |
| exceptions, RTTI | the **full** libsupc++ (the newlib nano one has no unwind tables: a throw could not leave `__cxa_throw`) and libgcc's ARM EHABI unwinder |
| memory helpers | `memcpy`, `memmove`, `memset`, `memcmp`, `strlen`, `strcmp`, the `__aeabi_mem*` forms (GCC emits some by itself) |

Three parts of libsupc++ are replaced, so that apps do not share state and
do not use a system heap:

- `__cxa_get_globals(_fast)`: one 12-byte exception state per app thread
  (libsupc++ has one for the whole system, as newlib has no threads);
- `__cxa_allocate_exception` / `__cxa_free_exception`: exception objects on
  the slot heap. The header before each one is the ABI's
  `__cxa_refcounted_exception` for ARM EHABI, 128 B, checked by a
  `static_assert` from `<unwind.h>`;
- the terminate handler: an uncaught exception ends only the app thread
  (`fatal: uncaught C++ exception (std::terminate)`), not the system.

## 7.2 The ARM runtime: the ARM root's OS, and `arm_sup`

The ARM runtime is ARM code, so it can serve only ARM apps, and it must run on
the core that runs the app.

| | ARM root (native ARM apps) | RISC-V root (ARM guests on Core 1) |
|---|---|---|
| where | `main.cpp`, `ELF_NATIVE_RT` | `tests/rp2350-unix-mixt/arm_sup/arm_rt.c` |
| export table | `g_app_exports[]` + `APP_RT_SYMBOLS` | `shared/arm_sup_exports.h` (100 names), table built by `arm_exports.c` |
| heap lock, guards | µOS++ mutexes (2 cores, 2 threads per app) | none: Core 1 switches tasks only when a task yields |
| exception state | per app thread (`proc_slot_t::eh_globals`) | per task |
| unwind tables | SCL's registry and `__gnu_Unwind_Find_exidx` (SCL) | the app's table from the task slot, else `arm_sup`'s own (`__exidx_start` / `__exidx_end`) |
| uncaught exception, `abort` | `fatal: ...`, the thread ends | `[ARM guest] fatal: ...`, the task ends |

Each runtime name is declared by its linker name (an `asm` label), so the
linker pulls it from libsupc++ or libgcc; only its address goes into the
table. The OS API itself stays the `sys` table passed to `app_entry`.

**Why the runtime for ARM guests is on Core 1, not on Core 0:** sending
each call to the RISC-V OS would make every `new` a round trip between the
cores; and the unwinder cannot run on Core 0 at all, since it walks the ARM
app's registers and stack and Core 0 is a RISC-V core.

## 7.3 The RISC-V runtime: the RISC-V root's OS, and `rv_sup`

The same parts, for RISC-V apps, built from the RISC-V toolchain's full
libsupc++ and libgcc's DWARF unwinder (`unwind-dw2.o`, `unwind-dw2-fde.o`).

| | RISC-V root (native RISC-V apps) | ARM root (RISC-V guests on Core 1) |
|---|---|---|
| where | `main.cpp`, `ELF_NATIVE_RT` (the kernel links libsupc++ of the `rv32imc/ilp32` multilib) | `tests/rp2350-unix-lite/rv_sup/rv_rt.c`: 8 KB of SRAM at `0x2007C000`; libsupc++ and the unwinder in flash at `0x103F0000` (`rv_sup_xip.bin`, 33.8 KB, in the ARM root's image) |
| export table | `g_app_exports[]` + `APP_RT_SYMBOLS` (the ARM-only names left out) | `shared/rv_sup_exports.h` (85 names), table built by `rv_exports.c` |
| heap | per slot, grows from the SRAM pool | per slot, starts at default and grows up to 4 extra regions via `RV_RPC_HEAP_GROW` (pool, then ARM PSRAM heap if present) |
| heap lock, guards | µOS++ mutexes | none: cooperative |
| exception state | per app thread | per task |
| exception object header | 96 B (`__cxa_refcounted_exception` on RISC-V) | 96 B |
| unwind tables | DWARF `.eh_frame`: each module registers its own (crtbegin's constructor calls `__register_frame_info`); the OS keeps each process's list in its heap (no fixed cap; was 18) and drops what is left at its end; the kernel's own registered at boot (`__eh_frame_start`, `unix_rv.ld`); lookups serialised across the two cores (`--wrap=_Unwind_Find_FDE`) | the same, per task (`--wrap=__register_frame_info`); `rv_sup`'s own tables registered at its start; libgcc's sort `malloc` fails (`rt_fde_malloc`), so lookups are linear |
| uncaught exception, `abort` | `fatal: ...`, the thread ends | `[RISC-V guest] fatal: ...`, the task ends |

A RISC-V module built with exceptions links the toolchain's `crtbegin.o`
first and `crtend.o` last (`libunix/build-rv/crtbegin-rv.o`, `crtend-rv.o`)
and `-T apps/app_elf_eh.ld`, which keeps `.eh_frame`; it links
`libgcc-app-rv.a` (libgcc without the unwinder), so it carries no second
unwinder (`libraries.md`, "RISC-V C++ and exceptions").

# 8. A process: code, data, heap and stacks

![Where an app lives: cached code is streamed into flash; the PSRAM code part is fallback/temp; without PSRAM everything is in its pool block](figures/slot-layout.svg){width=100%}

- `s_procs[16]` is a small trap-safe pointer table; process descriptors
  (~0.9 KB each, including dynamic slot state; an address space's L1 and
  VMA tables are in the PSRAM table pool, `dynamic_design.md` §5.5) are
  allocated from the SRAM pool on admission and freed on reap.
  Admission is OS-decided up to `MAX_PROC_SLOTS = 16` (`max_procs` is an
  optional cap, default `0`): it checks the descriptor, SRAM pool blocks,
  TLB space/thread bind, a runtime library window if the app uses `.lib`
  files, a dynamically allocated guest mailbox task, and a code-arena span
  (`code-vmem-smmu.md` §3.1.3.1/§11). The placement depends on the path:
  - cached path: code in flash extents; globals in the PSRAM `Cache Data`
    block (or process library window / fixed-VA VRAM for shared units);
    heap and main stack are two separate SRAM pool blocks;
  - fallback with PSRAM: code in the PSRAM app-area gap; globals + first
    heap in one SRAM pool block and main stack in a second block;
  - without PSRAM: code + globals + heap + main stack in one SRAM pool block;
  - opt-in paged path (`UNIX_CODE_PAGED`, native and guest single-module
    apps with the page-separated layout when `code_arena_kb > 0`): code in
    a dynamic executable PSRAM arena span backed by a persistent Flash
    extent with per-page CRC manifests, fixed RO pages resident/pinned, RX
    pages trap-stubbed until first fetch, LRU eviction/refill, guest
    `RV_RPC_CODE_FAULT`, and globals/heap/stack as above. General SCL
    arbitrary-layout page-aware loading, PSRAM/SD code stores and libraries
    inside paged apps remain future work (`code-vmem-smmu.md` §11).
  A second thread's stack is another pool block while that thread exists.
- The heap starts at 8 KB by default, or what the app declares with
  `UNIX_APP_NEEDS`. Native heaps grow by extra regions from the SRAM pool,
  then (ARM root only) the 1 MB PSRAM heap area, up to 7 regions (the
  PSRAM heap area and swap sizes assume `code_arena_kb = 0` (arena off); a
  nonzero code arena plus its reserved 4 KB PSRAM staging slot (active
  page-in staging is 4 KB SRAM) and 16-byte-per-page
  metadata is inserted before swap, `code-vmem-smmu.md` §11); guest
  heaps grow via `RV_RPC_HEAP_GROW` up to 4 extra regions. `operator new`
  finds the process from the calling thread (`current_proc()`, native) or
  the running task (`g_cur_slot`, `arm_sup` and `rv_sup`).
- Big data belongs in virtual memory (`mmap`, `sys_vmalloc`), not in the
  process heap.
- The sizes are in `os_config.json`: `default_stack_kb` (16),
  `thread_stack_kb` (4), `default_heap_kb` (8), `sram_pool_kb_arm` (260),
  `sram_pool_kb_riscv` (216), `max_procs` (0: dynamic admission capped by
  `MAX_PROC_SLOTS = 16`), `lib_area_kb / lib_window_kb` (8 windows)
  (README §6.6).

## 8.1 Code treatment modes for C/C++ apps

The process-placement bullets above describe where data lives; the same
record also selects how executable code is treated. The version-2 28-byte
`.unix_needs` record (`.flags` + `.overlay_pages`) gives four paths:

| Mode | How C/C++ code is placed | Notes |
|---|---|---|
| Default cached | stream-linked into a Flash `FK_APP` extent via SCL patch 0007, executed XIP; full `.lib`/newlib/C++ runtime support | normal path; globals in PSRAM `Cache Data`/library window/fixed VA |
| `UNIX_CODE_IN_SRAM` | whole app (code + globals + heap + stack) in one SRAM pool block, never cached | SRAM speed; no libraries; small self-contained apps |
| `UNIX_CODE_PAGED` | single-module page-separated code linked into a persistent Flash extent (`paged=1`, per-page CRC-32 manifest) and executed from a dynamic span of the PSRAM code arena; fixed `.rodata`/metadata pages resident/pinned, RX `.text` pages trap-stubbed and demand-loaded on first fetch | native and guest, both roots; no `.lib` imports yet; every retained function must start on a 4 KB boundary; arena-off falls back to normal cache/PSRAM path |
| `UNIX_CODE_PAGED` + `.overlay_pages` | base app reserves trailing pages as a fixed overlay window; read-only `UNIX_CODE_OVERLAY` images are loaded with `sys_overlay_load()` (guest RPC `RV_RPC_OVERLAY_LOAD`) into their own Flash `FK_APP` entries and remapped in place with `code_vmem_remap_pages()` | overlays are self-contained code/rodata with no writable `.data`/`.bss` and no imports; old overlay pointers become invalid; switching does not require relinking the base app |

A paged app is still built by the normal loader on Core 0: first `exec`
measures the app and stream-links it directly into its Flash extent; later
execs reuse the persistent entry and fixed `code_base` span via
`code_vmem_alloc_span_at_isa()` (or allocate a new span/extent when busy).
Each page-in verifies its CRC-32 manifest, copies through the 4 KB SRAM
`s_code_stage`, installs into cached PSRAM with XIP/cache maintenance, and
verifies the installed bytes. RX pages may be evicted back to trap stubs
under the `code limit N` LRU policy and refill on the next fetch; fixed
pages stay pinned; `code vm_can_evict()` refuses to reclaim pages of a
running multi-threaded native process or a guest not blocked in its fault
RPC. On exit/kill, `elf_release()` frees the live arena span/backing while
the Flash extent and `Cache Data` globals block remain cached.

For C++ authors this means: ordinary C++ apps (global constructors,
exceptions, RTTI, `new`/`delete`, libraries) should stay on the cached path
where the runtime is linked normally. A paged/overlay app must be
single-module, page-separated (see `tests/rp2350-unix-mixt/paged/
app_elf_paged.ld` with `SUBALIGN(4096)` and a kept `.rodata.paged_align`),
and carry no `.lib` imports; overlays additionally must be read-only
self-contained code/rodata. The current fixtures use direct `app_entry` or
libunix `main()`; generalized arbitrary-layout C++/library paging remains
future work (`code-vmem-smmu.md` §11). Guest paged apps use the same file
and loader, with instruction-fault traps forwarded as `RV_RPC_CODE_FAULT`
(mailbox opcode 30) to Core 0 and Flash-write/overlay-load operations
synchronized through `sup_halt_req`.

# 9. Guest apps (the other ISA, on Core 1)

- **The loader runs on the root, in `proc_spawn`**, for both kinds of
  objects: relocation is data work, so a RISC-V OS relocates an ARM object
  and the other way round.
- **Imports of an ARM guest resolve against `arm_sup`.** The names are in
  `tests/rp2350-unix-mixt/shared/arm_sup_exports.h` (an X-macro), used
  twice:
  - `arm_sup/arm_exports.c` builds the table: the number of entries, then
    the addresses in that order. Word 7 of `arm_sup`'s vector table points
    at it; word 8 is `&g_arm_api`, the `sys` table of the guests;
  - Core 0 (`main.cpp`, `arm_sup_resolve`) has the names and reads the
    addresses from the `arm_sup` image in its own flash
    (`g_seed_arm_sup_bin`), so linking needs no running Core 1.
- Core 0 writes word 8 into the app's `__unix_sys`.
- **The task slot** (`rv_task_slot_t`, in both `rv_sup/rv_bridge.h` and
  `shared/guest_bridge.h`, which describe the same mailbox; 80 bytes,
  checked by a `static_assert`): code address, entry offset, argument,
  stack top, the command / state / exit / stop words, for C++ guests
  the heap bounds, `.init_array` / `.fini_array` and the unwind table, and
  for the libraries `lib_hdr` (their window header), `lib_code` and their
  unwind table.
  SCL's loader builds the sorted `.ARM.exidx` table and registers it on
  Core 0; Core 0 reads it back with `__gnu_Unwind_Find_exidx (image base)`
  and puts it in the task slot. `rv_sup` uses only the constructor and
  library fields.
- **`arm_task_run`** (Core 1, on the task's stack): clears the task's
  exception state and atexit list, sets up the heap, runs `.init_array`,
  calls `app_entry`, runs the atexit list and `.fini_array`, and ends the
  task with the exit code.
- **RISC-V guests** (`rv_sup`, on the ARM root): the same, with
  `rv_sup`'s table (`rv_sup_exports.h`): heap (the slot's first region, then
  up to 4 regions from Core 0, `RV_RPC_HEAP_GROW`), `new`/`delete`, `atexit`, exceptions (DWARF frame tables,
  registered by each module), RTTI, `errno`.
- A guest gets no threads (`thread_create` returns `-1`) and shares Core 1
  cooperatively with the other guests.

# 10. RISC-V: the relocation applier

`include/reloc/riscv-reloc.hpp` (header only) and `apply_relocs_riscv()` in
`reloc-loader.cpp` (patch 0003):

- `place_module` takes `EM_RISCV` as well as `EM_ARM` and records it in
  `module::machine`; `apply_relocs` takes `SHT_RELA` (12-byte entries,
  explicit addend) for RISC-V and `SHT_REL` for ARM.
- Types: `32`, `32_PCREL`, `BRANCH`, `JAL`, `RVC_BRANCH`, `RVC_JUMP`,
  `CALL`, `CALL_PLT`, `PCREL_HI20`, `PCREL_LO12_I` / `_S`, `HI20`,
  `LO12_I` / `_S`, `ADD8/16/32`, `SUB6/8/16/32`, `SET6/8/16/32`. Branch
  ranges are checked. `RELAX` and `ALIGN` are ignored: nothing is relaxed,
  so the code stays as the assembler made it.
- A `PCREL_LO12` names the `auipc` (its symbol is the label of the
  `auipc`); its value is that of the `PCREL_HI20` at that site, looked up
  in the same section.
- No `GOT_HI20` and no TLS: apps are not PIC and have no thread-locals. An
  unknown type is logged (`[scl] riscv: unsupported relocation type NN`)
  and refused.
- ARM, for comparison: `ABS32`, `TARGET1`, `THM_CALL`, `THM_JUMP24`,
  `MOVW` / `MOVT`, and with exceptions `PREL31`, `TARGET2`.

# 11. Concurrency

- **One loader context at a time:** `proc_spawn` reads under `s_fs_mtx`;
  the SCL lock (`scl_loader_lock` / `unlock`, a recursive µOS++ mutex)
  covers placing and relocating. Loads into different slots share no
  memory.
- **No unload while code runs:** a slot is reused only after all its
  threads (or its guest task) ended; the unwind registration is removed
  then.
- **The unwinder's table list** (SCL's registry: `DL_EXIDX_MAX` entries,
  `4 × MAX_PROC_SLOTS = 64`: an app's code block, its libraries' block and
  each shared library unit) is shared by both cores and changed under the
  loader lock.
- **No lazy binding:** everything is bound at load.

# 12. Memory (measured)

| | ARM root | RISC-V root |
|---|---|---|
| RAM in the linker script | 496 KB (top 16 KB: `rv_sup` 8 KB, mailbox, its stack) | 488 KB (top 24 KB: `arm_sup` 20 KB, mailbox, its stack) |
| guest supervisor | `rv_sup.bin`, 5,796 B in SRAM (the supervisor and the C core of RISC-V guests: heap, exit, errno, atexit), and `rv_sup_xip.bin`, 33,864 B, in flash at `0x103F0000` (libsupc++, libgcc's DWARF unwinder, their frame tables) | `arm_sup.bin`, 19,144 B: the supervisor and the C++ runtime of ARM guests (libsupc++, the unwinder; built with `-ffunction-sections -Wl,--gc-sections`) |
| C++ runtime in the kernel | the full libsupc++ and the ARM EHABI unwinder, about 10 KB of flash | the full libsupc++ and libgcc's DWARF unwinder, about 32 KB of flash, with the kernel's frame tables (registered at boot) |
| what is left | ~4.5 KB free above the heap limit (the µOS++ heap is a fixed 32 KB, peak use ~28.4 KB) | the µOS++ heap: 53,968 B with the 12 KB main-thread stack (peak use 45,696 B over `--all`) |

The RISC-V root's µOS++ heap is what is left between its stacks and
`arm_sup`: 53,968 B (from `0x2006CD30` to `0x2007A000`) with the 12 KB
main-thread stack. µOS++ allocates thread stacks from it (2 KB at least
each on RISC-V). Its peak use over the whole `--all` self-test is 45,696 B
(the self-test prints `OS heap: peak ...` before its totals); below that
the boot stops with `bad_alloc`, and `unix_rv.ld` refuses less than 46 KB.
The PSRAM test at boot borrows 8 KB that are still unused then (the ARM
root's heap area, the RISC-V root's SRAM arena, before the TLB starts) instead of keeping its own
buffers: that gave this heap 8 KB, and the ARM pool its 260 KB (in the
shared SRAM arena). So a
new static SRAM buffer on that root must be weighed against this heap; the
shell's `rx` / `tx` have no buffer of their own for that reason, they
borrow the SRAM pool's largest free block.

# 13. Tests

**QEMU** (`mps2-an505`, Cortex-M33; riscv32 `virt` for RISC-V apps):

| What | Result |
|---|---|
| CPPDEMO native, the loader block of `main.cpp` | 11 checks pass, both destructors run, heap fully free |
| CPPEH native | 9 checks pass: throw / catch of an `int` and a class, a throw through 6 frames with destructors, `throw;`, `catch (...)`, an exception in a constructor under `new`, `std::exception`, `dynamic_cast`, `typeid`; the exception state clear and the heap free after |
| an uncaught `throw`, native | `fatal: uncaught C++ exception (std::terminate)`, only that thread ends |
| CPPDEMO and CPPEH as ARM guests: linked against `arm_sup`'s table, run by `arm_task_run` (`arm_rt.c` as is) | 0 failed checks, heap fully free |
| an uncaught `throw` in an ARM guest | `[ARM guest] fatal: uncaught C++ exception (std::terminate)`, the task ends with `-1` |
| RISC-V apps natively (OPER-RV, TPC-RV, MAT-RV, the `apps_rv` built-ins) | the right output and exit codes |
| error paths | an unknown import: `[scl] unresolved import: NAME`; a linked executable: `not a relocatable object (build it with -r)` |

**Board** (Waveshare RP2350-PiZero, 16 December 2026):

| | ARM root | RISC-V root |
|---|---|---|
| boot self-test, `--all` (27 apps) | 89 pass / 0 fail | 89 pass / 0 fail, with CPPDEMO and CPPEH as guests |
| `mux.py --test` | 19 / 0 | 19 / 0 |
| `test-shell.py` | 26 / 0 | 26 / 0 |

The self-test's C++ group (2 checks per app): `exec cppdemo-arm.elf` /
`cppeh-arm.elf`, then `wait`; the app returns the number of its failed checks,
so exit 0 is a pass.

**Board, 18 December 2026** (`--all`, 58 apps and 34 libraries): ARM root
348 pass / 0 fail / 1 skipped at 512 KB arena with four paged fixtures; RISC-V root 341–342 pass / 0 fail / 3–4 skipped with four paged fixtures and 351 pass / 0 fail / 4 skipped with all ten paged+overlay fixtures (arena off: 321 pass / 0 fail / 4 skipped). Both include
a C++ app that ends the hard way (an uncaught exception; out of memory in `new`, after `new (std::nothrow)` returned null), for each ISA: then another app in its slot and the app normally again (6 checks per ISA, plus 1 for the guest: its heap grew from Core 0 and all came back; plus 1 on the RISC-V root: no ended process keeps unwind tables). The RISC-V C++ library apps (`cyc-fmif-c1-c2-cpp3`,
`eh-cppeh-ehx`: a throw in `cppeh` caught in `ehx`, `sh-cppsh`, `sa`, `sb`,
`nl`) pass natively on the RISC-V root and as guests with `rv_sup` on the
ARM root.

# 14. What C++ allows

| Feature | ARM apps (both roots) | RISC-V apps (both roots) |
|---|---|---|
| templates, classes, virtual functions | yes | yes |
| global variables (`.data`, `.bss`) | yes | yes |
| global objects with constructors / destructors | yes | yes |
| `new` / `delete`, `malloc` / `free` | yes, on the slot heap | yes, on the slot heap |
| function-local statics (guarded) | yes | yes |
| exceptions, RTTI | yes (`-fexceptions -frtti`) | yes (`-fexceptions -frtti`, with crtbegin/crtend and `app_elf_eh.ld`) |
| `thread_local` | no | no |
| standard library | header-only parts, what the export list has, newlib (`libc-arm.lib`) | header-only parts, what the export list has, newlib (`libc-riscv.lib`) |

No `iostream`, `std::string` or containers that allocate through the
library: they need parts of libstdc++ that are not exported.

# 15. Decisions

| Question | Decision |
|---|---|
| file format | the compiler's relocatable object, `.elf`, long names (`name-arm.elf`, `name-riscv.elf`) |
| loader | SCL's `scl::reloc`, cloned and patched by `scripts/clone-deps.sh` |
| program support | on the app side, libunix (`crt0`: `main (argc, argv)`) |
| process memory | cached app: code in flash, globals in PSRAM `Cache Data`/library window/fixed VA, heap + main stack in separate SRAM pool blocks; fallback with PSRAM: code in PSRAM gap, globals + heap in one pool block and main stack in another; without PSRAM: code + globals + heap + stack in one block. Pool max 324 KB ARM / 280 KB RISC-V shared with TLB frames; sizes from `UNIX_APP_NEEDS`, defaults, or learned values |
| app code | normal cached path: the flash app store when cached (steps 4–5), streamed directly into the extent via SCL patch 0007; fallback: the PSRAM app area's 256 KB code part at `0x11080000` (in the pool block without PSRAM). Opt-in code treatment: `UNIX_CODE_IN_SRAM` whole app in one SRAM pool block; `UNIX_CODE_PAGED` page-separated single-module code in a 512 KB PSRAM executable arena backed by a persistent Flash extent with per-page CRC manifests and LRU eviction; `UNIX_CODE_OVERLAY`/`.overlay_pages` read-only images swapped through a fixed trailing window via `sys_overlay_load()` |
| file limit | cache path: the 12 MB app store extent (FAT streaming, no whole-file/code RAM staging); fallback: the largest free gap of the app area, or without PSRAM the pool's largest free block; seeded files up to the app store; pushed files 216 KB (`xfer.py`; 221,184 B) |
| libgcc soft float for RISC-V | in the app (`-lgcc` with `-r`), so one `.ELF` runs on both roots |
| C++ runtime for ARM guests | in `arm_sup` on Core 1, with the same names as the ARM root's OS |
| C++ runtime for RISC-V apps | in the RISC-V root's OS (native) and in `rv_sup` (guests); `rv_sup`'s libsupc++ and unwinder in flash at `0x103F0000`, its core in 8 KB of SRAM |
| RISC-V unwind tables | DWARF `.eh_frame`, registered per module by crtbegin; per-process lists, dropped at the process's end |
| guest `new` / `delete` | in the supervisor, on the slot heap; nothing goes to Core 0 |

# 16. Not done

Guest heap growth is implemented (up to 4 extra regions via
`RV_RPC_HEAP_GROW`); remaining limitations:

- **A sorted frame-table lookup in `rv_sup`:** throws in RISC-V guests
  search linearly (9.11).
- **Smaller RISC-V files:** libgcc's soft float built without relaxation
  (about a third of the file), or a `printf` without `%f` for apps that do
  not need it.
- Section 9 of `elf_combinations.md` lists every limit with its cause and
  how it could be lifted.
- **Code-VMEM / dynamic admission:** the code-arena core and state machine,
  `code_arena_kb` layout, Flash-backed persistent `UNIX_CODE_PAGED`
  native/guest path (`paged.c` and normal libunix `paged_main.c`, per-page
  CRC manifests, SRAM staging, LRU eviction/refill, cached `code_base`
  reuse, `RV_RPC_CODE_FAULT`), Level-2A overlays (`UNIX_CODE_OVERLAY`,
  `.overlay_pages`, `sys_overlay_load()`, `RV_RPC_OVERLAY_LOAD`,
  `code_vmem_remap_pages()`, A/B/A fixtures, guest Flash-write park) and
  OS-decided dynamic process admission up to `MAX_PROC_SLOTS = 16` (pool
  descriptors, runtime library windows, dynamic guest tasks, optional
  `max_procs` cap; arena-off `code_arena_kb = 0` leaves non-paged paths
  unchanged) are implemented in `code-vmem-smmu.md` §3.1.3.1/§11. Remaining
  future work: general arbitrary-layout SCL page-aware loading, PSRAM/SD
  code stores, libraries inside paged apps and hardware W^X for privileged
  native apps.
