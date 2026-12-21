---
title: "Globally shared library code: PIC, GOT/PLT and SCL on RP2350-UnixMixt"
subtitle: "Can one flash copy of a shared library serve every process slot?"
date: "21 December 2026"
---

# 1. Question and short answer

Today a library file is copied to flash once (`FK_LIBFILE`). For an
ordinary library, its **linked code is still linked once per process slot**
(`FK_LIBUNIT`: one copy per live process slot, up to `MAX_PROC_SLOTS = 16`).
Two apps in the same slot share a unit; apps in different slots do not. The
globals of a unit live in that process slot's dynamically allocated 64 KB
PSRAM library window, and the unit's code is linked specifically for those
addresses. A self-contained library marked with
`.unix_share` instead uses the implemented global fixed-VA flavor
(`FK_LIBSHARE`, Section 8.8): one flash code copy for every slot and
private copy-on-write VRAM data at fixed VAs per process, at the cost of
an SMMU trap on every writable-data access.

The question analysed here is whether the RP2350 UnixMixt OS, its SMMU
architecture (`libtlb_smmu`) and its SCL loader can instead keep **one
flash copy of a library's code for all process slots**, with per-slot data
windows, by building the library as PIC (GOT/PLT, `-fPIC`, a data-base
register), ideally with `scl::static`.

The answer has three parts.

| Case | Verdict |
|---|---|
| **As a drop-in change using `scl::static`** | **No.** `scl::static` is a hosted, ARM-only, full-RAM loader for `-fPIC -shared` `ET_DYN` images. It copies the whole image into RAM, patches the copy's GOT and main's GOT, uses `std::vector`/`std::string`, and has no notion of a process slot or a per-slot PSRAM window. It cannot execute R-X from flash and cannot support RISC-V. |
| **General stateful libraries, ARM root and ARM guests** | **Technically possible, but only as a deliberate ABI + loader + flash-store redesign.** It needs single-pic-base code (`-fPIC -msingle-pic-base -mpic-register=r10 -mno-pic-data-is-text-relative -mlong-calls`), a **slot-wide GOT base register** whose GOT offsets are fixed globally per library (or one monolithic global code bundle), a new global code cache entry, per-slot GOT/data relocation, and a reserved-register ABI across the OS, apps, supervisors, callbacks and C++ runtime. This is not a small extension of `scl::static`. Prebuilt newlib/libm/libgcc objects and C++ exception metadata are major practical obstacles. |
| **General stateful libraries, RISC-V root and RISC-V guests** | **Not with the stock toolchain/standard PIC, but RISC-V can have its own PIC version.** The RISC-V linker here rejects `-shared` and `-pie`; GCC has no `-msingle-pic-base` equivalent; local/static data and string literals remain PC-relative even with `-fPIC`; `R_RISCV_GOT_HI20` is PC-relative to a GOT that would have to change per slot; and prebuilt libc/libm/libgcc objects are not PIC. Because the ARM and RISC-V libraries are separate builds already (`name-arm.lib`, `name-riscv.lib`), the RISC-V version does **not** have to copy ARM's GOT/PLT/r10 scheme: it can use a RISC-V-specific method (a custom base-register PIC ABI, a constrained `gp` small-data variant, explicit context-pointer code, or remain per-slot without code sharing). Each has a different cost; see Section 7. |
| **Another route using the actual SMMU: fixed virtual data addresses per ASID** | **Yes, functionally — the only way to get "real" shared libraries from the existing SMMU without PIC/ABI changes**, at a severe performance cost. Link a library once with code at a fixed flash address and writable data at fixed *virtual* addresses in the VRAM window (`0x60000000`–`0x6FFFFFFF`). Every process's `tlb_space_t` maps those same VAs via `tlb_mmap_in`/`TLB_MAP_FIXED` to private CoW/demand-zero pages, so code addresses are identical in all slots, including non-PIC ARM/RISC-V and prebuilt libraries. But every library-data load/store traps (~2.1 µs native TLB hit, page-in/swap extra, guest RPC worse), and code cannot run from VRAM. See Section 8 for the detailed technique, costs and limits. |

The recommendation is therefore:

1. **Keep the present per-slot linked units as the normal model** for both
   ISAs. It is simple, already supports C/C++ exceptions, cycles, callbacks,
   guest supervisors and all existing libraries.
2. Do **not** replace the loader with `scl::static`. The closest SCL model
   is `scl::xip-static` (split R-X/RW, `r10` GOT base), but it is still a
   single-module, single-instance ARM design with per-module `r10` and a
   cross-call trampoline, not a multi-slot shared-code loader.
3. **Treat the two ISA builds as two PIC versions with their own
   particularities.** A shared library already exists on the card as an ARM
   file and a RISC-V file. The ARM version can use generated PIC with
   single-pic-base `r10` and GOT (plus PLT avoidance via `-mlong-calls`).
   The RISC-V version can use a RISC-V-specific PIC method (Section 7):
   either a custom base-register/GOT ABI, a limited `gp`-small-data form,
   explicit context pointers, or no shared-code optimisation at all.
   Neither ISA has to use the other's relocation or register scheme.
4. If a shared-code experiment is wanted, start with **small source-built
   ARM PIC libraries** (not newlib/libm and not C++ exception fixtures) and
   a slot-wide `r10` GOT base, with the changes listed in Section 10. Keep
   the current per-slot path as the fallback for non-PIC libraries and for
   RISC-V until a RISC-V PIC method is implemented and tested. Do not make
   one-copy sharing the default until the reserved register, callbacks,
   unwinder, guest supervisor and flash-store cases are tested.
5. A narrow workaround exists for **stateless or context-pointer libraries**:
   if a library has no writable globals and receives all per-process state
   through a pointer, its code can be shared even without a GOT on both
   ISAs. That is a source/API contract, not general support for existing
   `.lib` files; for RISC-V it is also the least invasive starting point.
6. If binary/API compatibility and toolchain neutrality matter more than
   speed, the **SMMU-aliased fixed-VA data technique** in Section 8 is
   genuinely a "real" shared-library mechanism using the existing
   `libtlb_smmu`: no PIC ABI/register change, both ISAs, non-PIC and
   prebuilt code can be linked once. Its blocker is cost, not
   impossibility: every writable-data access is a data trap, so use it
   only for cold/state-light libraries or a compatibility experiment, not
   for libc, `printf`, hot C++ or guests.

The rest of this document gives the evidence and the design space.

# 2. What is shared today

This is the baseline against which the PIC design must be compared.

## 2.1 The three flash-store objects

From `docs/libraries.md` and `tests/rp2350-unix-lite/main.cpp`:

| Store kind | Key | Contents | Shared between slots? |
|---|---|---|---|
| `FK_LIBFILE` | file name, size, CRC | The `.lib` file exactly as on the card | Yes: one copy per library file and ISA |
| `FK_LIBUNIT` | library file CRCs, imported unit extents/generations, **slot**, minus in-use pinning | Code, sorted `.ARM.exidx`, export table, initial globals image; linked for one slot's run addresses | **No**: one unit per slot; `reserved[0] = slot + 1` |
| `FK_LIBSHARE` | library file CRCs, imported unit extents/generations, ISA/build/share flavor; **no slot** | Code, sorted `.ARM.exidx`, export table, page-aligned initial data template, fixed `share_va` | Yes: one global entry per ISA/root build (`.unix_share` flavor, Section 8.8) |
| `FK_APP` | app file, library CRCs, unit refs, OS build; slot if it uses per-slot units | The app and its per-app libraries, linked together | Per app; bound to a slot when it uses per-slot units, global (`slot = 0`) when all its shared units are `FK_LIBSHARE` |

A process's library window is allocated from a runtime bitmap:

```
LIB_WINDOW_BASE + win_id * LIB_WINDOW_KB
= 0x11100000 + win_id * 64 KB      (lib_area_kb = 512 / 64 KB = 8 windows by default)
```

Windows are taken only when a process actually uses `.lib` files and are
freed at exit; `max_procs` is an optional process cap (`0` default, dynamic
admission bounded by `MAX_PROC_SLOTS = 16`).

The first `kLibHdrBytes` (528 B, `sizeof(lib_hdr_t)` rounded to 8) hold
`lib_hdr_t`: `__unix_sys`, constructor/destructor arrays, and unwind table
ranges. The rest is allocated first-fit to the globals of the units used
by apps of that slot. At a cache hit, each unit's initial globals are
copied into its range and `.bss` is zeroed; the code itself is already in
flash at the unit's run address.

## 2.2 Why the code copy is per slot

Libraries are currently built as `ET_REL` with `-fno-pic` (`ELF_COMMON` in
`tests/rp2350-unix-mixt/elf-app.mk`), partially linked with `-r`, and
loaded by `scl::reloc`'s `load_split_set_no_init()` or, on the flash-cache
path, the source-backed `measure_split_set_no_init()` /
`load_split_set_stream_no_init()` (patch 0007). The split loader puts
non-writable sections (code, constants, unwind tables) in the code area and
writable sections (`.data`, `.bss`, `.init_array`, `.fini_array`) in the data
area. It applies **absolute and PC-relative relocations** to both. The
streaming variant fills and relocates code one scratch-sized chunk at a
time and feeds a strict run-address-ordered sink, so the linked code never
needs a contiguous RAM buffer (the 12 MB flash extent is the target).

Consequently:

- the address of every library global is baked into the code (or into a
  PC-relative literal in the code);
- two slots have different window addresses, so they cannot share code
  linked for different data addresses;
- a library that imports from its app is linked again with that app,
  because the app's addresses are also baked in.

The raw `.lib` file is already one flash copy; what is duplicated is the
**linked unit**. For a library used in all live slots there can be one unit
per live slot (up to 16), each with its own code and its own export table. In the built-in
test set (`--all`: 58 apps, 34 libraries) this is still well inside the
12 MB app store, but the duplication is real and grows with the number of
slots and large libraries. (`libc-arm.lib` alone is 215,408 B = 210 KB
as a file, about 122 KB of code and about 5 KB of globals.)

## 2.3 Limits that shape any replacement

| Constant | Value | Consequence for shared code |
|---|---:|---|
| `max_procs` | 0 (optional cap) | OS-decided dynamic process admission up to `MAX_PROC_SLOTS = 16`; descriptors allocated from the SRAM pool, optional `max_procs` cap accepted 0..16 (`code-vmem-smmu.md` §3.1.3.1/§11, implemented) |
| `lib_window_kb` | 64 KB per process | Process GOT and data must fit after the 528-byte header |
| `lib_area_kb` | 512 KB | 8 × 64 KB runtime window pool by default; additional PSRAM after the windows/heap (opt-in `code_arena_kb > 0` plus reserved 4 KB PSRAM staging slot and 16-byte/page descriptor metadata; active staging is 4 KB SRAM) shifts `TLB_PSRAM_SWAP_OFF` down, while `code_arena_kb = 0` (arena off) leaves the 5.5/6.5 MB nominal swap tier unchanged |
| `code_arena_kb` | 512 | Executable code arena after the heap/library area (current JSON 512; 0 disables). `cmake/os-config.cmake` validates multiple of 4, 0–4096 KB, ≤65535 pages, and `lib_area_kb + psram_heap_kb + code_arena_kb + CODE_ARENA_META_KB ≤ 4096`; portable core is `tlb_smmu/code_vmem.c`, host-tested by `tests/code-vmem` (191 checks) |
| library files looked at | dynamic per ISA | Root `*-arm.lib`/`*-riscv.lib` files are listed into the workspace; no fixed 24-file cap |
| libraries merged per app | 15 (`kMaxLibs` 16 incl. app) | One `scl::reloc` module set |
| `kMaxLibs` / `MAX_SET` | 16 | A single app links at most this many library modules |
| `MAX_SECTIONS` in `scl::reloc` | 64 | C++ sections are merged by `app_elf.ld`; new GOT-related sections must respect this |
| `DL_EXIDX_MAX` | 64 (`4 × MAX_PROC_SLOTS`) | Registered ARM unwind tables; shared code changes the ownership/refcount model |
| `LIB_HDR_MAX` / `guest_bridge.h` | 16; task slot 80 B | Guest mailbox and header changes must keep both roots' layouts identical; guest task IDs decoupled from process slots |

# 3. Platform constraints: no hardware remapping

It is worth separating what the SMMU can do from what a conventional
hosted OS dynamic linker relies on.

## 3.1 RP2350 has no MMU

UnixMixt runs on RP2350 with `libtlb_smmu`. The SMMU is **software
emulation**:

- the ARM MPU or RISC-V PMP closes only the 256 MB virtual-memory window
  `0x60000000`–`0x6FFFFFFF`;
- every load, store or atomic in that window traps; the handler decodes the
  instruction, walks a two-level page table and emulates the access;
- a TLB hit costs about 2.1 µs (documented in `docs/ABSTRACT.md` and the
  SMMU docs);
- **code cannot execute from the virtual window**: only data can live
  there. Flash and PSRAM code runs directly at physical addresses. The
  code arena (`code_arena_kb > 0`, current 512; 0 disables; `code-vmem-smmu.md`)
  executes from cached PSRAM physical addresses via trap-stub demand paging;
  it does not make VRAM executable.

Outside that window, addresses are physical. There is no per-process page
table, ASID or TLB for flash, SRAM or PSRAM: those direct addresses cannot
be remapped per process, and a shared flash code page cannot be mapped to
several different GOT pages. The MPU/PMP only provide permissions and the
trap window.

Inside the VRAM window there **is** a real per-process `tlb_space_t`,
ASID and 2-level page table, and it *can* map the same virtual address to
different physical pages per process. That enables a genuine same-virtual-
address shared-library layout — see Section 8 — but every access to that
window traps (~2.1 µs on a native TLB hit, page-in/swap extra, guest RPC
extra). It is therefore unusable for hot general-purpose globals/GOT, and
code still cannot execute there; it is useful for cold/state-light data or
as a compatibility experiment, not as a fast replacement for direct PSRAM
library windows or PIC.

## 3.2 Flash and PSRAM layout

- Library code, if global, is read-only XIP in the flash app store
  (`0x10400000` and above); the 16 KB XIP cache is shared by both cores
  and by flash/PSRAM reads.
- Per-slot data windows are direct cached PSRAM at
  `0x11100000 + slot × 64 KB`. PSRAM has a cached alias (`0x11000000`
  region) and an uncached DMA alias; UnixMixt code uses the cached alias.
- Arena-off baseline PSRAM layout (`code_arena_kb = 0`; current JSON 512): 512 KB L2 tables, 512 KB app
  area, 512 KB library windows, 1 MB ARM heap (kept as swap on RISC-V), then
  the fast swap tier: 5.5 / 6.5 MiB nominal minus the top 32 KB swap bitmap
  (1,400 / 1,656 usable 4 KB slots). Setting `code_arena_kb > 0` inserts the
  executable code arena + reserved 4 KB PSRAM staging slot (active staging is
  4 KB SRAM) + 16-byte/page descriptor metadata after the heap/library area,
  shifting `TLB_PSRAM_SWAP_OFF` and
  reducing nominal swap; `PSRAM_SWAP_MB_STR` is generated by
  `cmake/os-config.cmake` from `TLB_PSRAM_SWAP_OFF`, not hardcoded in
  `main.cpp`. Runtime code-VMEM integration is behind `CODE_ARENA_PAGES > 0`
  (callbacks, ARM `tlb_usagefault_hook`, RISC-V `tlb_code_fault_rv` called
  from `tlb_emulate_rv.c`, `codetest` and `code [info|stats|limit|evict|reset]`,
  and the `UNIX_CODE_PAGED` native/guest path/fixtures in
  `tests/rp2350-unix-mixt/paged/`: `paged.c` and normal libunix
  `paged_main.c`, first `exec` stream-links into an `FK_APP` Flash extent
  (`dyn-share-objhdr-v5`, per-page CRC manifests verified on page-in and
  `flash check`), later runs reuse the cached arena `code_base` span, globals
  in PSRAM `Cache Data`, SRAM-staged Flash page-ins, fixed RO pages
  resident/pinned, LRU eviction/refill with `can_evict`, BUSY retry, guest
  `RV_RPC_CODE_FAULT` forwarding and kill/exit cleanup; old PSRAM-backed
  `paged_load` is the no-Flash fallback; libraries are not allowed in paged
  apps yet). General arbitrary-layout SCL page-aware loading and PSRAM/SD
  code stores remain future work (`code-vmem-smmu.md` §11).
- Flash writes already have a strict protocol (`flash_txn_begin/end`,
  Core 1 parked, XIP off, cache clean/invalidate). A global code entry would
  be written once when first provisioned, exactly like a current unit's
  code, and then never modified per slot. That part fits the existing
  machinery; the problem is the addressing model, not flash coherency.
- The code in flash is immutable while it runs. It cannot contain
  per-slot addresses, and NOR flash cannot be rewritten word-by-word during
  `exec`.

## 3.3 Dual roots and guests

A library ISA determines where it runs:

- an ARM library runs natively on the ARM root, and as a guest on the
  RISC-V root under `arm_sup` (Core 1);
- a RISC-V library runs natively on the RISC-V root, and as a guest on the
  ARM root under `rv_sup` (Core 1).

The two roots are separate firmware images, built with separate
`build_id`s and separate flash stores (a rebuild/root change invalidates
cached entries). Any shared-code flash entry must be keyed by the OS
build and ISA, and the loader on Core 0 performs relocation for both native
and guest apps (relocation is data work).

If ARM libraries become globally shared, the ARM guest supervisor
`arm_sup` (in `tests/rp2350-unix-mixt/arm_sup/`) and its task context
switch must participate in the register ABI. `arm_ctx_switch` already
saves/restores `r4–r11`; the task's initial `r10` and a per-task GOT base
must be added to the mailbox/task setup. The shared mailbox layout is
checked by `static_assert(sizeof(rv_task_slot_t) == 80)` in both
`rv_bridge.h` and `guest_bridge.h`; extending it requires updating both
files and all producers/consumers.

# 4. PIC and GOT/PLT on the project's compilers

All compiler checks below were made locally with the pinned xPack
compilers:

- `arm-none-eabi-gcc` / `g++` 15.2.1-1.1.1;
- `riscv-none-elf-gcc` / `g++` 15.2.0-1.1.

They are compile/toolchain checks, not board tests. The host has both
compilers in `xpacks/.bin`.

## 4.1 ARM: three different `-fPIC` shapes

### A. Plain `-fPIC -shared` (default ARM PIC)

A test shared object built with:

```
arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -mfloat-abi=hard \
  -mfpu=fpv5-sp-d16 -mlong-calls -Os -ffreestanding -nostdlib \
  -fPIC -shared -Wl,--hash-style=sysv lib.c -o lib.so
```

is an `ET_DYN` with two `PT_LOAD` segments (R-X and RW) and `.rel.dyn`
containing `R_ARM_GLOB_DAT` and `R_ARM_RELATIVE`. It is a normal hosted
shared object, but its code computes the GOT base from the program counter:

```asm
@ bump(), default -fPIC
ldr  r3, [pc, #24]     @ literal = 0x1104 (GOT - PC-related offset)
add  r3, pc            @ r3 = this code's .got base
ldr  r2, [r3, #20]
```

Local static data and string literals are reached by **PC-relative**
`R_ARM_REL32` addresses (`add rX, pc`), not through the GOT. Both facts are
fatal to one flash copy with per-slot data:

- the GOT base is tied to the code's PC; moving the RW image to a per-slot
  PSRAM address breaks the `add r3, pc` computation;
- local `.data`/`.bss` and `.rodata` string addresses are tied to the
  linked image.

It is fine for `scl::static`'s model (copy the whole image into one RAM
buffer), but not for shared XIP code with per-slot data.

### B. `-msingle-pic-base` with `r10`/`r9`

With:

```
-fPIC -msingle-pic-base -mpic-register=r10 \
-mno-pic-data-is-text-relative -mlong-calls
```

the compiler reserves `r10` as the GOT base (the default PIC register
without `-mpic-register` is `r9`). The same `bump()` becomes:

```asm
@ bump(), -msingle-pic-base -mpic-register=r10
ldr  r3, [pc, #24]      @ literal = 0x14 (offset inside .got)
ldr.w r3, [r10, r3]     @ r3 = GOT[r10 + 0x14]
ldr  r2, [r3, #0]       @ g_data
```

More importantly, in an `ET_REL` object made with `-r` the relocations for
**all** data references are `R_ARM_GOT_BREL` (printed as `R_ARM_GOT32` by
some binutils):

- global/imported data: `R_ARM_GOT_BREL` to the symbol;
- static/local data (`.LANCHOR0`, `.LANCHOR1`): `R_ARM_GOT_BREL` to the
  local symbol;
- string literals (`.LC0` in `.rodata`): `R_ARM_GOT_BREL` to the local
  literal symbol;
- external and self-defined function calls with `-mlong-calls`: loaded
  through the GOT and called indirectly with `blx r3`; there is **no
  `.plt`**.

That is the key difference from default ARM PIC: no data access is
PC-relative to the library's own image, so the code can stay at one fixed
flash address while every GOT entry and every writable data object is
resolved to a different slot's base.

The flags are also visible in the linked `ET_DYN` form: if one builds a
`.so` with `-msingle-pic-base -mpic-register=r10`, the output has
`R_ARM_GLOB_DAT` entries in `.rel.dyn` for data/function symbols (and no
`.plt` when `-mlong-calls` is present; see 4.1 C). The linked `.so` still
puts its `.got` in the RW segment; it is the base register, not the
default PC-relative formula, that makes a per-slot GOT possible.

**Caveat: the linker's GOT offsets are relative to the start of `.got`.**
Trying `-Wl,--section-start=.got=0x4000`, or moving `.got` with a custom
linker script, did **not** make the generated literals include `0x4000`:
the literals stayed `0x14`, `0x10`, etc. The linker treats each module's
own `.got` start as offset zero. Therefore, if several shared libraries
must use one common slot-wide `r10`, their GOT blocks cannot simply be
placed at arbitrary per-slot addresses without either:

1. assigning each library a global offset in the slot GOT and resolving
   its `R_ARM_GOT_BREL` relocations with that offset at revision time (for
   example from an `ET_REL` object through an extended `scl::reloc`); or
2. linking the libraries that share code into one monolithic bundle with
   one `.got` and one layout.

This is one of the main design consequences explored in Section 6.

### C. `-mlong-calls` and why `.plt` is a trap for per-slot GOTs

The project's ARM flags already include `-mlong-calls`. Its effect on PIC
code is important:

| ARM link | External call lowering | `.plt` |
|---|---|---|
| `-fPIC -shared` (no `-mlong-calls`) | `bl ext@plt`; PLT stub loads the GOT slot | Yes: `.plt` and `.rel.plt` (`R_ARM_JUMP_SLOT`) |
| `-fPIC -shared -mlong-calls` | load GOT slot with `[r10, offset]`, then `blx r3` | No `.plt`, only `R_ARM_GLOB_DAT`/`R_ARM_JMP_SLOT` as appropriate |

A generated PLT stub without `-mlong-calls` looked like this:

```asm
ext@plt:
    movw ip, #0x1118
    movt ip, #0
    add  ip, pc             @ address of a GOT slot, fixed by PC
    ldr.w pc, [ip]
```

The slot address is a fixed function of the text PC. If the RW segment
(including `.got`) is copied to a different per-slot PSRAM address, that
stub still reads the flash image's old GOT address, not the slot copy.
This is exactly the reason SCL's `xip-static` needs `bind_host_imports()`
to pre-bind PLT slots into the flash image before programming (and why its
cross-library imports need a trampoline). For globally shared code with a
per-slot writable GOT, keep **`-mlong-calls`** (or otherwise guarantee no
PLT), so calls use the `r10` GOT directly. The linker's PLT stubs are not
something the loader can relocate per slot because the stub is in shared,
immutable flash.

### D. ARM C++ objects under single-pic-base

A non-optimised C++ test with virtual functions and RTTI, compiled with
single-pic-base and `-r -T app_elf.ld --force-group-allocation`, produced:

```text
.rel.text:
  R_ARM_GOT_BREL   _Znwj                  (operator new, external)
  R_ARM_GOT_BREL   _ZTV1D / _ZTV1B        (vtables)
  R_ARM_GOT_BREL   .LANCHOR0              (static int)
  R_ARM_GOT_BREL   _ZdlPvj                (operator delete)
.rel.data:
  R_ARM_ABS32      _ZN1BD1Ev, _ZNK1B1fEv, ...
```

With exceptions and RTTI, additional metadata appears:

- `.ARM.exidx` and `.ARM.extab` contain `R_ARM_PREL31` entries and a
  `R_ARM_TARGET2` reference to a typeinfo object;
- `.data.rel.ro.*` sections (vtables and typeinfo) have `R_ARM_ABS32`
  entries to typeinfo, runtime typeinfo vtables, name strings and member
  functions. With the project's `app_elf.ld` these were merged into
  `.data` by orphan placement (or can be named explicitly in a revised
  script).

The `R_ARM_GOT_BREL` references in `.text` are slot-independent if the
module GOT layout is fixed; the GOT *contents* are per-slot if they point
at writable data. The `R_ARM_ABS32` entries in `.data`/vtable/typeinfo
objects must be applied to the per-slot copy of that data. And the
`.ARM.extab` `R_ARM_TARGET2` target is a subtle C++ issue: if it points at
typeinfo that lives in a per-slot data copy, its value differs between
slots while `.ARM.extab` is in shared flash. Section 6.5 returns to this.

In a minimal `-fPIC -shared` C++ check (throw an `int` and derive a class
with a virtual destructor), GCC 15.2.1 linked successfully and emitted
only `R_ARM_GLOB_DAT` entries for `__cxa_throw`, `_ZTIi` and
`__cxa_allocate_exception`. That is a narrower result than the earlier
note in `docs/cpp_apps_design.md` ("`R_ARM_REL32 against _ZTIi` cannot be
used when making a shared object"), which is not reproduced by this
minimal case. Toolchain acceptance is not the same as correctness for
per-slot data: the vtable/typeinfo/exception-table relocations and the
runtime callback model still have to be handled. Real project C++ fixtures
must be used as the acceptance test, not this tiny example.

## 4.2 RISC-V: no standard single-pic-base and no shared/pie linker

Checks with `riscv-none-elf-gcc` 15.2.0:

### Compiling `-fPIC`

`-fPIC -c` is accepted. For a test file with an external global
`g_ext_data`, local static data, a string literal and a call:

```text
.rela.text:
  R_RISCV_GOT_HI20       g_ext_data
  R_RISCV_PCREL_LO12_I   .L0
  R_RISCV_PCREL_HI20     .LANCHOR0      (static int -> .data/.bss)
  R_RISCV_PCREL_HI20     .LC0           (string literal)
  R_RISCV_CALL_PLT       ext
```

GCC uses a PC-relative GOT lookup (`auipc` to a GOT entry) for a default
visibility external symbol, but uses **direct PC-relative `auipc`**
(`R_RISCV_PCREL_HI20`) for local/static data and even string literals. With
a shared flash code copy, direct PC-relative local data is linked to the
one address in the original link; copying `.data`/`.bss` to another slot's
window breaks every such access. Unlike ARM, there is no
`-mno-pic-data-is-text-relative` option that forces local symbols through
the GOT.

### Linking `-shared` / `-pie`

Both the GCC driver and the binutils linker reject them:

```text
riscv-none-elf-ld: -shared not supported
riscv-none-elf-ld: -pie not supported
```

`-fPIC -r` works and keeps `R_RISCV_GOT_HI20` / `R_RISCV_CALL_PLT` /
`R_RISCV_PCREL_*` as relocations in an `ET_REL` object. Thus an
`ET_REL`-based loader could in principle see the relocations, but `scl::reloc`'s
RISC-V applier (`include/reloc/riscv-reloc.hpp`) currently handles neither
`R_RISCV_GOT_HI20` nor the full GOT/small-data model. Adding a
`GOT_HI20` resolver does **not** by itself solve the multi-slot problem:
its value is the address of a GOT entry minus the PC of the instruction in
shared flash. A GOT in one slot's PSRAM window is at a different distance
from the same flash instruction in every slot, so the PC-relative
`auipc` immediate cannot be shared. It would need a GOT base register or
a per-slot copy of the code.

### No `-msingle-pic-base`; `gp` is not a substitute

`riscv-none-elf-gcc --help=target` has no PIC-register / single-pic-base
option. `-msmall-data-limit=N` did not generate `%gp_rel` in the checked
`-mno-relax` objects; small-data `.sdata` objects still got normal
`R_RISCV_PCREL_*` relocations. Even if the linker relaxation path were
used, `gp` is an ABI small-data pointer with a signed 12-bit (±2 KB)
offset, rather than a general GOT base for a 64 KB window, and the
project explicitly sets `-msmall-data-limit=0` because apps do not own
`gp`. `-ffixed-x3` is accepted by GCC but does not change the addressing
model.

### Prebuilt RISC-V libraries

The same newlib/libm/libgcc constraint applies, and the RISC-V libraries
are even larger (`libc-riscv.lib` is 560,692 bytes as a file). There is no
standard RISC-V `.so`/PIE path in this toolchain to use as a starting
point.

## 4.3 Prebuilt toolchain libraries are not PIC

This applies to both ISAs and is a practical blocker even on ARM.

`tests/rp2350-unix-mixt/libs/Makefile` builds libraries by linking the
library sources with:

- `libunix-<isa>.a` and `libgcc-app-<isa>.a` for ARM;
- `libunix-<isa>.a` and `libgcc-app-<isa>.a` for RISC-V;
- for `libc-arm.lib` / `libc-riscv.lib`, it extracts objects from the
  toolchain's prebuilt `libc_nano.a` (newlib-nano) and renames a few
  allocator/system-call symbols;
- `m-arm.lib` / `m-riscv.lib` links functions pulled from the toolchain's
  prebuilt `libm`.

Those newlib, libm and libgcc objects were compiled without
`-msingle-pic-base -mno-pic-data-is-text-relative` and without a reserved
`r10`. Rebuilding only the small `sys.c` glue as PIC does not make the
prebuilt objects PIC:

- non-PIC objects contain absolute/PC-relative references to their own
  data and cannot have their data moved to a per-slot window;
- even a stateless prebuilt helper can clobber `r10` as an ordinary
  callee-saved register unless it is rebuilt with `-ffixed-r10` or
  wrapped;
- rebuilding newlib/libm/libgcc for the PIC ABI would require their
  sources and a substantial toolchain rebuild, outside the project's
  current build scripts.

A scale check: the existing `libc-arm.lib` has 1,483 `R_ARM_ABS32`
relocations in its source-linked `ET_REL` form. A PIC build would turn
many of those into GOT entries; even before de-duplicating symbols this
suggests GOT storage in the order of several kilobytes per slot for libc
alone (4 bytes per entry; 1,483 entries would be about 6 KB). That is
material in a 64 KB slot window that also has to hold globals. The custom
test libraries are much smaller and are the realistic pilot targets until
newlib/libm are rebuilt.

# 5. Evaluating SCL's loaders

SCL (`build/xpacks/@dan-maio/SCL-shared-new`, patches under
`patches/SCL-shared-new/`) offers several models. They differ in exactly
the dimensions this problem needs: RAM vs XIP, base register, call style,
hosted containers.

## 5.1 `scl::static`: the full-RAM shared-object loader

What it does (from `include/static/shlib-loader.h`,
`src/static/shlib-loader.cpp`, `include/static/module.h`,
`src/static/module.cpp`):

1. `elf_reader` validates an ARM little-endian **`ET_DYN`** ELF; the
   lower layer is `loader::elf_image::parse`, which rejects non-ARM and
   non-shared files.
2. `shlib_loader::load_bin()` copies every `PT_LOAD` segment into a
   caller-supplied RAM buffer sized to the image (`get_binary_size()`).
3. `populate_helper_sections()` locates `.rel.dyn`, `.rel.plt`,
   `.dynsym`, `.dynstr`, `.hash`, `.init_array`/`.inits` for the library;
   main's dynamic tables come from a linker-generated `_reloc` block and
   `_DYNAMIC`/custom sections.
4. `patch_shlib()` writes the library's GOT entries inside the RAM copy:
   `R_ARM_RELATIVE`, `R_ARM_ABS32`, `R_ARM_REL32`, `R_ARM_GLOB_DAT`,
   `R_ARM_JUMP_SLOT` (`R_ARM_COPY` is special), plus TLS offsets
   (`TPOFF32`, `DTPOFF32`, `DTPMOD32`).
5. `patch_main()` writes resolved library addresses into **main's own
   GOT** (journaling words so `unload()` can restore them byte-for-byte).
6. `Module` runs constructors, supports `sym()` lookup and reference
   counting, and on unload runs destructors, restores main's journal,
   unpublishes exports and releases the buffer.

Why it is not a solution here:

| `scl::static` assumption | UnixMixt requirement it conflicts with |
|---|---|
| Copies the **whole** library (code + data + GOT) into a RAM buffer | Library code must stay as one read-only flash copy across slots; copying into RAM gives one RAM copy per process slot, not shared flash code |
| Relocates code and GOT together at one buffer base; default `-fPIC` uses PC-relative GOT | A per-slot GOT in PSRAM is not at the linked PC-relative offset from flash code; `scl::static` has no `r10`/single-pic-base split |
| Arms only: `ET_DYN`, ARM relocation vocabulary, `.hash` | Must support both ISAs, especially RISC-V, where `ld` does not even support `-shared`/`-pie` |
| Main is a single linked firmware with `_reloc`/GOT patchable by `patch_main()` | UnixMixt is an OS whose apps are `ET_REL` processes; the OS kernel is not a `-pie` main with a dynamic GOT, and apps are linked per process/slot |
| Uses hosted C++ (`std::vector`, `std::string`, `std::unique_ptr`, `std::optional`, new/delete, TLS handling) | Kernel/guest code is freestanding with a small C++ runtime; current apps deliberately avoid libstdc++ containers. Pulling the hosted containers into every root/supervisor is a new runtime dependency and flash/RAM cost |
| One `Module` per loaded object in a single global symbol table; `unload()` restores main | Needs per-slot symbol tables, six simultaneous slots, guest tasks on Core 1, flash-store pinning/eviction and shared code lifetime; no single main GOT exists |

Could `scl::static` be modified? Yes, but at that point its distinguishing
pieces (whole-image RAM copy and main GOT patching) are exactly the parts
being replaced. The XIP adapter is a better starting point.

## 5.2 `scl::xip-static`: closer, but still module-oriented

`include/xip/static/adapter.hpp` and `src/xip/static/adapter.cpp` are the
closest existing SCL design:

- build the module as a **split** `-fPIC` `.so` with
  `-msingle-pic-base -mpic-register=r10 -mno-pic-data-is-text-relative`,
  R-X code+rodata in flash, RW in RAM, `VA == file offset` for the text;
- keep code in place (XIP), copy only the RW segment to RAM;
- set `r10 = got_base` when entering the module;
- `bind_host_imports()` must run on a writable copy **before the blob is
  programmed to flash**. It resolves external `R_ARM_JUMP_SLOT` entries
  against main's `.dynsym` (or `set_symtab()`) and writes them into the
  flash GOT because the PLT stub reaches its GOT slot PC-relatively and
  the flash image can only clear bits afterwards;
- cross-library function imports go through `xip_cross_call`: the PLT
  GOT slot points at the trampoline, which looks up the target among
  loaded `SModule`s, swaps `r10` to the callee's `got_base`, calls the
  target, restores the caller's `r10`, and returns. Its assembly has
  EHABI unwind directives and preserves FP argument registers so
  exceptions/hard-float can pass through;
- the module registry is a fixed array of 8 `SModule*`; there is one
  `SModule` per module (`text_base`, `data_base`, `got_base`,
  `flash_data_base`, resolver/relocation spans, RAM pointer). Unload frees
  the RAM segment and unregisters its exidx.
- `fw::link_context::from_self()` requires a `-pie -Wl,-E` firmware with
  `_DYNAMIC`; otherwise a symbol table must be supplied with
  `set_symtab()`. `patch_main()` walks main's GOT/PLT slots to support
  direct calls from main.

What is usable as a reference:

- the split R-X/RW image shape and `VA == file_offset` requirement;
- the `r10` GOT-base concept and the discovery that PLT stubs cannot reach
  a GOT at a different address without pre-binding;
- the `bind_host_imports()` idea of resolving fixed-target imports when
  provisioning flash;
- EHABI `.save` directives around register-swapping trampolines.

Why it is not enough:

| `xip-static` | Requirement |
|---|---|
| One module = one `SModule`, one `got_base`; no per-process slot state | Multiple slots/apps each need their own GOT/data window for the same shared code |
| `r10` is per **module**; calls between modules must swap `r10` | General callbacks, virtual calls, function pointers passed to OS/runtime and C++ exceptions can enter module code without going through a known cross-call PLT; per-module `r10` needs thunks around every such entry. The existing `docs/psram_flash_apps_design.md` already rejected per-module `r9`/`r10` for this reason |
| PLT slots live in the flash image and must be pre-bound before programming | Per-slot function/data addresses vary per process; with `-mlong-calls` ARM can avoid PLT and use `r10`-relative GOT, but that is a different loader rule |
| ARM only; `xip/relocate.cpp` and the adapter use ARM relocations, `R_ARM_JUMP_SLOT`, ARM exidx; no RISC-V `-shared`/`-pie` | Both ISAs required; RISC-V needs a different answer |
| Main is `-pie`/`_DYNAMIC` or a supplied symtab; patches main's GOT | UnixMixt's kernel is a fixed image, apps are `ET_REL`; need the OS/supervisor/unit export-table resolver and per-process tables |
| `SModule` linked into one router; global image arena; no store key/slot eviction | Need flash-store keys, global code lifetime/refcounts across slots, cache hit/miss, `lib rm`, guest mailbox |

Thus `xip-static` proves parts of the mechanism on ARM, but a globally
shared multi-slot loader would be a **new loader model**, not a
configuration switch.

## 5.3 `scl::reloc`: the loader already in the OS

The project patched `scl::reloc` with patches 0001–0007:

- `load_no_init()` / `load_split_no_init()` / `load_split_set_no_init()`;
- `measure_split_set_no_init()` and `load_split_set_stream_no_init()`:
  `loader::byte_source` inputs, chunked fill/relocate, a run-address sink
  (4 KB flash-sector writer), source-backed symbols/sections and sorted
  exidx collected in caller scratch;
- code/data split with separate buffers and run addresses (`area{buf, run}`);
- module groups with cyclic imports and `ext_first` resolution order;
- ARM and RISC-V (`ET_REL`, SHT_REL/SHT_RELA) support;
- `module::used`, `data_used`, `exidx_base/count`, `machine`;
- sorted `.ARM.exidx` table at the end of code and `dl_exidx_register()`;
- freestanding, no heap in the loader itself, fixed `MAX_SECTIONS = 64` and
  `MAX_SET = 16`.

**Limits of the streamed loader (patch 0007):** freestanding/no heap;
`MAX_SECTIONS = 64`, `MAX_SET = 16`; coding streams into one contiguous
ascending run-address range (no scatter/back-patch; `.ARM.exidx` appended),
with caller `scratch` ≥32 B, `exidx` scratch 8 B per entry and RAM for
writable data; caller registers unwinds, runs constructors and commits/rolls
back the flash transaction; random-access `byte_source` inputs must stay
valid for later symbol/section queries; non-PIC `ET_REL` and supported
relocations only. Streaming removes whole-code RAM staging only; fallback
still needs the whole file in RAM. See `docs/cpp_apps_design.md` §4.1,
`docs/elf_combinations.md` §9.20 and `summary.md` for the full limits list.

It is the natural place for an ARM PIC experiment because:

- it already places code and data in separate areas with different run
  addresses;
- it already resolves local/global/UND symbols with correct Thumb bits;
- it already handles strong/weak export rules, groups and constructors;
- it has no `std::vector`/`std::string` in the loading path.

What it lacks for PIC:

1. ARM `R_ARM_GOT_BREL` (and any `R_ARM_GOT_PREL`/`GOTOFF32`/`BASE_PREL`
   forms emitted by other flags) in `common-elf-reader`'s
   `loader/arm-reloc.hpp`. Currently only `ABS32`, `TARGET1`, `TARGET2`,
   `REL32`, `PREL31`, Thumb calls/jumps and MOVW/MOVT are applied; the
   GOT relocation types are defined in `elf-types.hpp` but not implemented
   in the applier.
2. Synthetic GOT creation: an `ET_REL` object compiled with single-pic-base
   has **no `.got` section**; it only carries `R_ARM_GOT_BREL` references.
   The loader must allocate a GOT block and assign each referenced symbol
   a slot offset, then write `GOT* + addend` into the code literal.
3. Separate **global code relocation** from **per-slot data/GOT
   relocation**. The current loader resolves a module once at its final
   run addresses (`code_run`, `data_run`) and writes both areas. Shared
   code must be relocated once at its one flash address (all code
   relocations must be slot-independent), while data and GOT contents are
   rebuilt per slot.
4. A GOT base convention (one slot-wide `r10` with fixed per-library
   offsets, or monolithic bundle) and a loader/API to pass that base and
   the slot window; `module::data_run` alone is not enough.
5. Export metadata that distinguishes fixed code symbols from per-slot
   data symbols. Today a `FK_LIBUNIT` export table stores absolute
   `{hash, address, name}`; with shared code the exported function address
   is global, while an exported object's address depends on the slot's
   data allocation (or must be at a fixed offset from slot base).
6. New flash-store entry kinds/keys, pinning across slots and eviction
   rules, as described in Section 6.6.

RISC-V support in `scl::reloc` cannot be extended to general shared code
without solving the PC-relative local-data and GOT_HI20 issues in Section
4.2; that is a compiler/ABI problem, not just a missing relocation case.
It could still host a **separate RISC-V PIC variant** with its own method
(Section 7), but the ARM GOT/PLT scheme cannot simply be reused there.

# 6. What an ARM globally shared design would look like

This section describes the smallest coherent ARM design, assuming the
decision is made to pursue the experiment. It is deliberately concrete so
the cost and failure points are visible. It is **not** implemented by this
analysis and is not a proposed immediate change to the default model.

## 6.1 One slot-wide register base, not one base per library

The central choice is between:

- **per-library GOT base** (each library has its own `r10` value, as in
  `xip-static`): requires switching `r10` on every cross-library call,
  function pointer, virtual call, callback from OS/runtime and C++
  personality/handler path. SCL's cross-call trampoline handles explicit
  PLT calls but not arbitrary callbacks or baked vtable entries; the
  current project design note already rejected this as fragile. It also
  requires trampoline/EH metadata and adds call overhead.
- **slot-wide GOT base** (all shared PIC libraries of a process use the
  same `r10` value; each library's GOT block is at a fixed offset in that
  slot's GOT area): no switch on calls, returns, virtual dispatch,
  callbacks or OS→library calls. Cross-module calls only need a GOT slot
  to contain the callee's fixed code address (or another library's
  per-slot data address); the CPU register stays the same for the whole
  process. This is the only design that cleanly supports general C/C++
  libraries, callbacks and app imports.

With a slot-wide base the address of a library's GOT slot is:

```
r10 (per thread/process) + O_library (fixed globally) + local_got_offset
```

`O_library` must be the same in every slot because it is baked into the
shared flash code. The slot's GOT area must therefore reserve fixed
offsets; or all globally shared libraries can be linked into one bundle
with `O_bundle = 0`. The latter is simpler for the loader (one `.got`,
one `r10`) but makes the flash-store entry coarse: changing one library
invalidates/relinks the whole bundle and `lib rm NAME` drops all of it.
Per-library fixed offsets preserve per-library cache entries and invalidation
but need a global GOT offset allocator/manifest and enough space in each
slot window for the offset range used by that slot.

### Register / ABI contract

Choose **`r10`** (the SCL xip-static convention) or **`r9`** (ARM's
platform register; `-msingle-pic-base` defaults to it). Do not mix them.
The following contract was verified to compile on GCC 15.2.1:

| Code | Flags | Result |
|---|---|---|
| Shared PIC library | `-fPIC -msingle-pic-base -mpic-register=r10 -mno-pic-data-is-text-relative -mlong-calls` (no `-ffixed-r10`) | Compiles; compiler treats `r10` as fixed PIC base, never allocates it as scratch |
| Non-PIC OS, app, guest supervisor, runtime helpers | `-fno-pic -ffixed-r10` (or `-ffixed-r9`) | Compiles; `r10` (or `r9`) is never allocated as a general register |
| Both together | `-msingle-pic-base -mpic-register=r10 -ffixed-r10` | **Error:** `unable to use 'r10' for PIC register` |

Thus non-PIC code must be rebuilt with `-ffixed-r10`, while PIC libraries
must use `-mpic-register=r10` *without* `-ffixed-r10`. The invariant is
that while a thread/task runs an app, `r10` always equals that process's
slot GOT base.

Consequences:

- **OS kernel and `arm_sup`/`rv_sup`**: all C/C++ code that can run in a
  process thread and invoke callbacks must preserve `r10`. The µOS++
  Cortex-M context switch already saves/restores `r4–r11`, and `arm_sup`'s
  `arm_ctx_switch` saves `r4–r11`; so a thread/task switch preserves
  `r10` once the thread/task has a value. The initial process entry
  (`proc_trampoline`) and guest task entry (`arm_task_run`/task frame)
  must load `r10` with the slot's GOT base before running constructors or
  `app_entry`. Interrupt handlers and fault handlers in assembly must save
  or not use `r10`; C handlers compiled with `-ffixed-r10` do not allocate
  it.
- **Callbacks are the hard test.** The OS runs constructors/destructors
  and `atexit` handlers directly (`proc_trampoline`, `elf_run_fini`,
  `run_array`, `arm_rt.c`), and the prebuilt C++ runtime (`libsupc++`,
  libgcc unwinder) can call user handlers (terminate, atexit, personality,
  allocator callbacks in some library code). If a non-PIC runtime function
  clobbers `r10` and then calls a PIC library callback, the callback
  reads the wrong GOT. Rebuilding all such runtime code with
  `-ffixed-r10` (where possible) or wrapping every callback boundary to
  save/set/restore `r10` is required. The prebuilt newlib/libm/libgcc
  objects described in 4.3 do not obey this today.
- **Exceptions**: an exception unwinding from a PIC library to an app or
  another library must restore the process's `r10` before entering
  landing pads. SCL's existing `xip_cross_call` assembly uses
  `.fnstart/.save` EHABI directives to make the unwinder restore `r10`
  and FPU state; a slot-wide base avoids per-call swaps, but the unwinder
  and `__gxx_personality_v0` still need to preserve the invariant while
  they run runtime code and callbacks.
- **Threads**: all threads of one process share the slot GOT base, so a
  library sees the same per-process data (as today). Concurrent processes
  in different slots run the same flash code with different `r10` values;
  the hardware context switch saves each thread's register, so no global
  state in the library code changes.

## 6.2 Code, data, GOT and relocation split

Today one `FK_LIBUNIT` contains code + initial globals + export table. A
shared-code design splits that into:

### A global code object (hypothetical `FK_LIBCODE`)

One per library, cycle bundle, or monolithic bundle, keyed **without the
slot**:

- key: library file names/sizes/CRCs, imported shared-code entries
  (extent/generation), OS build ID, ISA; no `slot` field;
- contents: XIP code + constants + shared code-side metadata (sorted
  `.ARM.exidx`, constructor/fini arrays if their entries are fixed code
  addresses), the export table (`name hash`, kind function/object, code
  address or data-block offset), the code-side relocation metadata needed
  at provisioning, and the **initial data image** (`.data` bytes, `.bss`
  size) for per-slot initialisation;
- code relocation happens once when the global entry is written to flash:
  the code is placed at its final flash extent address and all
  slot-independent code relocations (`R_ARM_THM_CALL` within code,
  `R_ARM_GOT_BREL` resolved to `O_lib + got_slot_offset`, `R_ARM_PREL31`
  to fixed code/extab if possible) are applied before programming;
- no per-slot code patch is ever done. If a code relocation would depend
  on a per-slot address, the build must fail at provisioning/validation
  instead of silently baking one slot's address into shared flash.

### Per-slot state (in the slot window)

For each process using the shared code:

- **GOT block(s)** at the globally fixed offset(s) `O_i` within the
  process's GOT area; every GOT slot is filled for this slot:
  - function imports -> fixed shared code addresses (with Thumb bit) or
    OS/app runtime addresses;
  - data imports/definitions -> per-slot data window addresses;
  - local static/string `.rodata` entries -> shared flash rodata address
    or per-slot data address as appropriate;
  - `__unix_sys` -> address of this slot's `lib_hdr_t::sys` word;
  - vtable/typeinfo pointers -> canonical per-process data/flash addresses;
- **data blocks**: `.data`/`.bss` of each library (and `.data.rel.ro` if
  kept writable per slot) allocated per process in the slot window; copy
  the initial data image, zero `.bss`, then apply all data relocations
  (`R_ARM_ABS32`, `TARGET1`, `TARGET2`, `REL32`, etc.) using the
  per-process symbol map;
- **process header** `lib_hdr_t` extended with constructor/fini arrays in
  dependency order, unwind ranges, and GOT/data pointers or an index to
  the shared code entry.

At a cache hit (`exec`), the loader no longer links code: it copies the
initial data images into the slot window, relocates them and fills GOTs.
At a miss it creates/links the global code entry once, writes it to flash
using the existing `flash_txn`/park/cache-invalidate path, then prepares
the slot's data/GOT as at a hit.

Libraries that import symbols from their app become shareable in this
model because their import references go through per-slot GOT entries
resolved against the current app's symbols. That removes the current
classification that forces app-importing libraries to be linked into the
app's per-app extent. It also means the app's symbols' addresses (and data
in the app's block) are filled into the shared library's per-slot GOT.

## 6.3 GOT-offset layout options

### Option 1: fixed global offset per library (per-library code entries)

- Each library code entry gets a `got_offset` and `got_size` when created
  and stored in the flash directory/object header.
- Every slot window reserves a GOT region (say after the header) with the
  same global offset map; only libraries used in that slot need their
  blocks, but gaps at other libraries' offsets remain reserved. The loader
  checks that used blocks fit before using the window.
- The code's `R_ARM_GOT_BREL` relocation values include `got_offset`; they
  are resolved once at provisioning of the global code entry.
- Window cost: 4 bytes per distinct GOT entry × global offsets. For a
  conservative 24-library ISA limit the GOT region may need 8–32 KB or
  more depending on library mix; this reduces the current 64 KB data
  budget and may require raising `lib_window_kb` (and `lib_area_kb` or the
  PSRAM map). The offset allocator and `lib_window_kb` check must be
  designed together.
- Eviction: a global code entry cannot be dropped while any live app
  slot/app references it; dropping it drops all slot-bound apps linked
  against it, matching current unit dependency cleanup. Reusing its GOT
  offset only after all references are gone.

### Option 2: monolithic global PIC code bundle

- Link all shared libraries of an ISA (or a configured set) into one
  global code entry with one `.got`; `O = 0`. Every slot has one GOT block
  at the same offset.
- Pros: no per-library offset manifest/allocator; one `r10` base; a single
  code relocation; straightforward loader.
- Cons: a change to one library or dependency relinks/invalidates the
  bundle and all apps bound to it; all included libraries' code and GOT
  slots occupy flash/per-slot GOT even for apps that use only one; symbol
  collisions/ordering between library files must be resolved once
  globally; `lib rm NAME` becomes bundle granularity. Library code is still
  one flash copy across slots, so it is a valid fallback if per-library
  offsets prove too complex.

### Option 3: per-library GOT + `r10` switching (`xip-static` style) — rejected

Already explained in 6.1: safe for explicit cross-library calls through a
trampoline, unsafe or very costly for arbitrary callbacks, vtables,
function pointers and exception metadata; needs per-entry thunks. It is
worse than the current per-slot model for general C++, even though it
appears simpler for a single library.

### Option 4: SMMU/VRAM same-virtual-address mapping — see Section 8

The SMMU can map the same VRAM virtual address to private per-ASID pages
using the actual `tlb_mmap_in` + `TLB_MAP_FIXED|PRIVATE` CoW machinery.
That is a real alternative technique (Section 8), not just a variant of
the ARM PIC design: it fixes *virtual* data addresses instead of adding a
base register. For the ARM PIC/GOT design here it remains rejected for
hot data because every access traps and code cannot run there; Section 8
explains when it is useful and why it is not a general-speed replacement.

## 6.4 Relocations and build flags

For ARM PIC libraries that are expected to be globally shared:

```
-fPIC
-msingle-pic-base
-mpic-register=r10
-mno-pic-data-is-text-relative
-mlong-calls
```

plus the existing freestanding/language flags and a linker script that
keeps/merges C++ sections correctly. Important validation rules:

- **No text relocation may target a per-slot address.** Inspect the
  relocatable input and the provisioned code image. The only relocation
  allowed in code for a per-slot dependency is a GOT-slot offset
  (`R_ARM_GOT_BREL`), which is globally fixed; all actual addresses go into
  per-slot GOT entries.
- **No `.plt`** (or any PC-relative GOT-thunk code) in shared code; keep
  `-mlong-calls` (or verify linker flags produce no PLT). If a future
  toolchain emits PLT anyway, fail provisioning rather than accept a
  flash GOT that cannot be per-slot.
- `R_ARM_GOT_BREL` support must include **local** symbols (`.LANCHOR*`,
  `.LC*` string literals) as well as global/UND symbols; the current
  `sym_env` can resolve local symbols but `loader::arm` has no GOT
  relocation implementation yet. Preserve the Thumb bit for function
  values stored in GOT slots and the addend rules of the ABI.
- `R_ARM_ABS32`, `TARGET1`, `TARGET2`, `REL32`, `PREL31` in data and
  exception tables must be understood in the per-slot data relocation
  pass. C++ `app_elf.ld` currently relies on orphan placement for
  `.data.rel.ro.*`; make the layout explicit (writable data per slot) and
  re-check the 64-section cap and `--force-group-allocation`.
- TLS (`thread_local`) remains unsupported; the existing project avoids
  it. If added, TLS offsets/models (`TPOFF32`, `DTPOFF32`, `DTPMOD32`)
  would need per-thread, per-process handling and would not be solved by a
  GOT base alone.
- Libraries built with `-fno-exceptions`/`-fno-rtti` are the easiest PIC
  target; exception/RTTI libraries need the metadata work in 6.5.

## 6.5 C++ exceptions, RTTI and output tables

C++ is where a "one code copy" design needs extra care beyond ordinary
data.

1. **Vtables and typeinfo** normally live in `.data.rel.ro.*` and contain
   absolute pointers to functions, typeinfo objects, name strings and
   runtime typeinfo vtables. With per-slot data they can live in the
   slot's data window and be relocated per slot, as long as all references
   between modules resolve to the canonical per-process copy. Function
   pointers in vtables point to fixed shared code; a `virtual` call then
   works with no register switch because `r10` is slot-wide.
2. **Typeinfo identity** matters for `dynamic_cast`, `catch` and
   `typeid`. If a type is defined in one library and referenced by
   another/app, the per-process symbol map must pick one canonical
   definition and fill all GOT/data pointers to it. If the same typeinfo
   ends up in two per-slot copies, pointer comparison/name matching rules
   differ from the current linked-group behavior; the project already
   relies on GNU's name-based matching in some cross-library cases, but
   this must be tested rather than assumed.
3. **`.ARM.extab` catch tables** reference typeinfo via `R_ARM_TARGET2`.
   `.ARM.extab` is in the shared read-only code region. If typeinfo is in
   a per-slot data copy, the table's absolute/relative target differs per
   slot and cannot live immutable in flash. Options:
   - place canonical typeinfo and its dependencies in a **global**
     read-only region once (if no per-slot addresses leak in), so the
     extab target is fixed; or
   - build per-slot exception metadata (exidx/extab or a per-slot table
     with pointers to per-slot typeinfo) in the slot window and register
     that table with the unwinder, keeping only code shared.
   Either choice is loader/store work and must be reflected in the export
   metadata.
4. **`.ARM.exidx`** entries point to code and extab by PREL31; code
   addresses are fixed in shared flash, so a shared exidx table can be
   registered once globally for the shared code range (with lifetime
   tied to the global code entry) rather than once per slot. Current
   `DL_EXIDX_MAX = 64` (`4 × MAX_PROC_SLOTS`) and `dl_exidx_register/unregister` are
   per-unit/per-slot; shared code needs shared registration or
   refcounted registration, and `lib_hdr_t` guest ranges must identify
   the shared code range. If per-slot extab is chosen, each slot needs its
   own exidx/extab registration.
5. **Constructors/destructors and `atexit`**: `.init_array`/`.fini_array`
   entries are function addresses. If code addresses are fixed, the
   arrays can be shared read-only data, but each process must still run
   them with its own data/GOT. Destructors registered by constructors go
   into the per-slot `atexit` list; the callback invocation must preserve
   the slot-wide `r10` contract.
6. **RISC-V exception data** (`.eh_frame`, `.gcc_except_table`,
   `crtbegin`/`crtend` frame registration) is not part of the ARM-only
   pilot, but the same canonical-typeinfo/per-slot-metadata questions
   would arise if RISC-V ever got a base-register PIC ABI.

A practical pilot should first share C/C++ libraries with **no
exceptions/RTTI** (e.g. `shc`, `shp` with `-fno-exceptions -fno-rtti`) and
only then test `cppeh`/`ehx`, after deciding whether typeinfo/extab is
global or per slot.

## 6.6 Flash app store and OS changes

The existing app store is closely tied to per-slot units:

- `flash_obj_hdr`/`flash_dir_ent` (`FK_LIBUNIT`) store `reserved[0] = slot
  + 1`, `win_off`, `win_bytes`, `libs[]`, `libfiles[]`, `units[]`;
- the key includes the slot so a unit cannot be found in another slot;
- the unit's export table stores absolute `{hash, address, name offset}`
  for each export;
- `unit_get()` links a unit for a slot when missing and allocates a window
  range; `win_alloc()`/`win_free` manage ranges; `unit_evict_one()` drops
  slots' oldest unused units;
- `exec` pins units and files while running; an app/unit mismatch causes
  the app to be relinked;
- a guest `rv_task_slot_t` identifies the slot's `lib_hdr`, library code
  start and ARM exidx range.

A shared-code version needs at least:

| Area | Change |
|---|---|
| Store kinds | Add a global code kind — implemented as `FK_LIBSHARE` (5) in §8.8 — or split `FK_LIBUNIT` into a global code part and a slot-local state part; keep `FK_LIBFILE` for raw card files |
| Keys | Global code key = member files + imported global code entries + OS build + ISA; remove slot from code key. Slot-local state is not a flash object unless initial data is stored in the code entry |
| Export table | Symbol entries must distinguish functions (fixed global code address) from data (per-slot block-relative address or per-slot export table), and include dependency/version info |
| Pinning/eviction | A global code entry is pinned by any live unit/app in any slot; dropping it invalidates/drops all bound apps/units across slots; a slot window range is freed when its process ends |
| Window allocation | Reserve globally fixed GOT offsets or one bundle GOT; allocate data blocks per process dynamically (code uses GOT so data layout can vary per slot), initialize/relocate them on each start |
| Cache hit | Copy data images to window, zero `.bss`, relocate data, fill GOTs, fill `lib_hdr_t` constructors/unwind info; no code linking; document/print cache status |
| Cache miss | Link/relocate global code once for flash, write via existing `flash_txn`/park path; then prepare the slot's state; fallback without store can stay current per-slot (code in PSRAM) or global only if one run's code remains in PSRAM |
| `lib ls` / `lib rm` | List global shared code and per-slot window users; `lib rm NAME` drops global code and bound units/apps, refuses if any slot is running it |
| Guest bridge | Add GOT base / shared code description if needed; update both `rv_bridge.h` and `guest_bridge.h` together and keep `sizeof(rv_task_slot_t) == 80` (or bump deliberately with both sides) |
| Build ID/root | Global code entries are keyed by build ID; a root switch/reflash rebuilds them. The cache must never mix an ARM native build with a guest-supervisor build of another OS |

The app's own code remains a per-slot `FK_APP` unless apps are also rebuilt
PIC. That is sufficient for the stated goal (library code one global copy):
the app links at `exec` against the global library functions and the
current slot's library data addresses; its non-PIC code contains those
slot-specific addresses as today.

## 6.7 Guest ARM on the RISC-V root

On the RISC-V root an ARM `.lib` is executed by ARM guest tasks on Core 1
under `arm_sup`. A globally shared ARM library can be shared across ARM
guest slots only if:

- Core 0's loader creates the global ARM code entry in that root's flash
  store and fills each guest's slot window GOT/data;
- the task slot (or `lib_hdr_t`) conveys the slot GOT base (and shared
  unwind table info) to `arm_sup`;
- `arm_sup` and its linked C++ runtime are rebuilt to preserve the chosen
  base register (`-ffixed-r10` for non-PIC `arm_sup` code, PIC library code
  using `-msingle-pic-base`); its startup/task entry loads the task's
  `r10` and its context switch already saves/restores `r4–r11`;
- the guest's exports/imports resolve via the same per-slot GOT path,
  including `arm_sup`'s fixed export table (`arm_sup_exports.h`) and any
  C++ runtime/unwinder callbacks.

The RISC-V guest path (`rv_sup` on the ARM root) would remain per-slot
until RISC-V has a PIC ABI; its library code cannot share with native
RISC-V on the other root because they are different OS builds.

## 6.8 Cost and performance notes

No board or runtime implementation exists yet, so the following are
engineering estimates/considerations, not measured UnixMixt results.

**Benefits**

- One flash code copy per library (or bundle) across all slots instead of
  one linked unit per live slot (up to 16); raw `.lib` file duplication already
  avoided by `FK_LIBFILE`. For large libraries used in many slots this is
  the main flash-space and flash-write saving.
- One link/relocation of the code at global first use; later slots only
  relocate their data/GOT, not relink code.
- Shared code pages are naturally hot in the 16 KB XIP cache when several
  slots run the same library.

**Costs**

- Every data/string literal access in PIC libraries goes through
  `r10 + offset` (one extra load per access on ARM), and every external
  function call is GOT-indirect (`blx r3`), unless internal/local calls are
  optimized. This is slower and larger than current `-fno-pic` code
  (which uses absolute literals with `-mlong-calls` for calls too, so call
  cost is already indirect; data accesses become an extra indirection).
- Per-slot GOT space: 4 bytes per GOT slot. The current `libc-arm.lib`
  has 1,483 absolute relocations as a scale pointer; a PIC rebuild could
  require thousands of GOT slots, i.e. multiple kilobytes per slot for
  libc alone, in addition to its ~5 KB of globals and the 528-byte header.
  The 64 KB slot window may need to grow or the GOT layout must be tightly
  budgeted.
- Per-exec work: data copy + zero + relocation + GOT fill each start;
  currently a hit only copies pre-relocated data. Small compared with code
  linking, but more than today.
- ABI restrictions (`-ffixed-r10`, no register as scratch in all non-PIC
  code and runtime), rebuilding toolchain runtime objects, strict no-text-reloc
  validation, and C++ metadata complexity.
- Coarse cache invalidation for a library change (all apps/slots bound to
  its global code); with a monolithic bundle it is coarser still.
- Store/pinning complexity across slots and guests; failure modes if a
  global code entry is evicted while another slot is running (must be
  prevented exactly like current active-unit checks).

# 7. Two versions: ARM PIC and RISC-V PIC, each with its own method

The libraries already have **two ISA versions**: `name-arm.lib` and
`name-riscv.lib`. The OS chooses the file by the app's `e_machine` and
the root; the guest supervisors run the version of their ISA. There is no
requirement that the ARM and RISC-V versions have the same internal PIC
mechanism. In particular, RISC-V does not have to imitate ARM's GOT/PLT
and `r10`. Each version can be built, marked, loaded and cached with its
own method, subject to the same goals:

- one code copy in flash **per ISA/version/OS build** across all process
  slots of that ISA (not one code copy shared between ARM and RISC-V —
  those are different instruction sets);
- per-slot writable state (globals/GOT/context);
- correct calls, callbacks, C++ metadata and guest execution on that ISA.

This is the "two-version" possibility: the ARM version uses generated
GOT-based PIC, while the RISC-V version uses a RISC-V-specific method or,
at first, remains per-slot.

## 7.1 Comparing the possible methods per ISA

| Method | ISA | Code in one flash copy across slots? | State / GOT | Stock GCC/binutils today | ABI/runtime impact | Practical fit |
|---|---|---|---|---|---|---|
| **Single-pic-base + GOT** (`r10`/`r9`, `-mlong-calls`) | ARM | Yes, with redesigned loader/store and slot-wide GOT base | Per-slot GOT + data window; fixed GOT offsets or monolithic bundle | **Yes**: `-fPIC -msingle-pic-base -mpic-register=r10 -mno-pic-data-is-text-relative -mlong-calls` compiles; `R_ARM_GOT_BREL` loader support still needed | Reserve `r10`/`r9` across all non-PIC code/runtime; fixed-r10 invariant; callbacks/unwinder work | Best ARM route; pilot with source-built non-EH libraries first |
| **Custom base-register GOT for RISC-V** | RISC-V | Yes, with a custom ABI/compiler/linker/rewriter and loader | Reserve a register (natural choice `gp`/x3 or a dedicated `s11`/x27) as slot GOT/data base; fixed-offset GOT or monolithic bundle | **No**: no `-msingle-pic-base`, no `-shared`/`-pie`; must add backend option/new relocation or post-link rewrite and rebuild runtime/libs | Same global fixed-register invariant; RISC-V context/mailbox changes; prebuilt libc/libm/libgcc rebuild | Conceptually the RISC-V counterpart to ARM; substantial toolchain R&D, not a loader-only change |
| **GP-relative small-data variant** | RISC-V | Only if all shared per-slot data/GOT fits within ±2 KB of `gp` | `gp` = per-slot small-data anchor; no general GOT or tiny anchor; fixed offsets within 12-bit range | **No**: GCC 15.2.0 / pinned binutils test with `-msmall-data-limit=8` still emitted `auipc` PC-relative references; project uses `-mno-relax` and loader does no relaxation; would need custom assembly/linker/codegen | Similar register reservation plus severe 2 KB limit; libc (~5 KB globals + GOT) does not fit | Restricted to small, new libraries; not general `.lib` support |
| **Explicit context-pointer / stateless libraries** | Both (especially useful for RISC-V) | Yes: no writable static data, code + rodata in shared flash, state passed as an argument | Caller-provided `ctx*`; no GOT/base register needed if all imports are through `ctx` or fixed code/OS calls | **Yes** for code generation if source follows the contract (compile non-PIC or PIC and relocate code once globally); no compiler change | No new register invariant; source/API redesign; not binary-compatible with existing `.lib` files | Practical for new/reworked libraries; works on both ISAs |
| **Per-slot non-PIC units (current model)** | Both, especially RISC-V fallback | No: one linked code copy per live process slot (up to 16) | Per-slot data with absolute/PC-relative addresses baked in by loader | **Yes**: current `scl::reloc` path | None; already supports C++ exceptions, cycles, callbacks, guests | Safe default for RISC-V if no custom RISC-V PIC ABI is built |

## 7.2 The ARM version: GOT/PLT/r10 particulars

The ARM version is the design in Section 6, summarised as a build/loader
flavor:

- compile with `-fPIC -msingle-pic-base -mpic-register=r10
  -mno-pic-data-is-text-relative -mlong-calls` (or use `r9` consistently).
  The compiler emits `[r10 + offset]` GOT/data accesses and, with
  `-mlong-calls`, no PC-relative `.plt`; external calls go through GOT
  entries and `blx`;
- loader resolves `R_ARM_GOT_BREL` in code once when provisioning the
  global ARM flash code entry (including local `.LANCHOR*`/`.LC*` entries),
  and fills the per-slot GOT/data and relocates data per process;
- all non-PIC ARM code (kernel, apps, `arm_sup`, runtime helpers) is built
  with `-ffixed-r10` (or `-ffixed-r9`) and the thread/task entry loads the
  slot GOT base into `r10`; the PIC libraries use the PIC register without
  `-ffixed` (GCC rejects combining both);
- callbacks, C++ exception metadata/typeinfo, ARM guest mailbox and
  rebuilt toolchain libraries remain the difficult parts described in
  Sections 6.5–6.8.

PLT is an option only if it can be avoided or pre-bound before flash; for
this OS's per-slot GOT, `-mlong-calls` + GOT-indirect calls is the clean
ARM choice. A PLT stub in shared flash would still load a fixed
PC-relative GOT slot and cannot follow each slot's PSRAM window.

## 7.3 RISC-V version option A: custom base-register GOT ABI

If RISC-V is to have the same general capability as ARM (arbitrary
stateful C/C++ libraries, including existing-style globals and app
imports), the RISC-V version needs a **base register** of its own. The
stock toolchain does not provide one, so this option means extending the
toolchain or adding a build-time code-rewrite step:

1. **Choose a reserved register.** The RISC-V psABI reserves `gp` (x3)
   as the global pointer and expects code to leave it alone; the project
   already builds with `-msmall-data-limit=0` (`elf-app.mk`), so normal
   code does not use `gp` for a small-data anchor. `gp` is therefore the
   natural per-slot GOT/data base:
   - compile all non-PIC RISC-V code (kernel, apps, `rv_sup`, runtime
     helpers) with a flag that keeps `gp` out of allocation (`-ffixed-x3`
     was accepted by GCC 15.2.0; audit generated code and context
     switches), and load `gp` with the slot's base at thread/task entry;
   - compile PIC libraries with a new compiler option/ABI that emits
     `gp`-relative/`GOT` accesses using `gp` as the base. This is the
     direct counterpart of ARM `-msingle-pic-base -mpic-register=r10`, but
     **does not exist in the stock GCC 15.2.0 xPack**.
   - Alternatively reserve a callee-saved register such as `s11` (x27)
     if `gp` must remain available for ABI small-data; then all non-PIC
     code uses `-ffixed-x27`, and the context switch must save/restore
     that register. Using `tp` (x4) would collide with TLS/thread pointer
     semantics and is not recommended unless TLS is redesigned.
2. **Define the GOT/data addressing model.** RISC-V load/store immediates
   are only 12-bit signed (±2 KB). A general implementation needs either:
   - a per-slot **anchor** within ±2 KB of the base containing a table of
     pointers/offsets to the larger slot GOT/data blocks, and code
     sequences that load the anchor entry and index the GOT; or
   - a new relocation/codegen sequence (for example `lui`/`addi` against
     the base, or a custom GOT-block pointer in the anchor) that can reach
     the whole 64 KB window.
   A stock `gcc -fPIC` object's `auipc` + `lw` sequence for
   `R_RISCV_GOT_HI20` cannot be reused unchanged because its GOT target is
   PC-relative. A RISC-V-specific backend or post-link rewriter would have
   to convert GOT_HI20/PCREL_HI20 sequences into base-relative loads
   (for small fixed offsets) or multi-instruction anchor loads. This is
   why "just add `R_RISCV_GOT_HI20` to `riscv-reloc.hpp`" does not solve
   the problem: the GOT itself must be reachable from a per-slot base,
   not from the shared code's PC.
3. **Same loader/store model as ARM, in a RISC-V flavor.** The global
   code entry/key, per-slot GOT/data initialization, export metadata,
   symbol resolution and C++ metadata decisions are analogous to Section
   6, but the relocation plugin and generated code are RISC-V-specific.
   Function calls can stay PC-relative to fixed shared code/OS functions
   (or go through the base-relative table for app-specific imports);
   callbacks and exception handlers must preserve the base register
   (`gp`/`s11`) and restore it on unwinding, exactly like ARM `r10`.
4. **Toolchain/library rebuild.** Stock RISC-V `ld` cannot produce
   `-shared`/`-pie`; `libc-riscv.lib`, `m-riscv.lib` and `libgcc-app-rv`
   are prebuilt non-PIC; all of these would need rebuilding or wrapping
   for the custom base ABI. A RISC-V custom ABI is therefore a larger
   project than the ARM loader extension, not a build-flag switch.

If built, this option gives RISC-V the same slot-wide GOT + per-slot data
model as ARM and allows arbitrary stateful libraries without per-module
GOT switching. It is the recommended RISC-V path **only if** the project
wants general RISC-V shared code and is willing to maintain a compiler/ABI
extension.

## 7.4 RISC-V version option B: `gp` small-data variant (limited)

A much smaller RISC-V experiment is to set `gp` per process slot and keep
all shared-library per-slot data and a small GOT/anchor within the signed
12-bit range of `gp`:

- code uses fixed `gp`-relative offsets (no PC-relative data addresses),
  and `gp` changes per slot just like ARM `r10`;
- it needs `gp` to be preserved by all non-PIC code/runtime and set at
  process/task entry; `gp` is already an ABI-reserved pointer, which helps
  conceptually;
- capacity is the hard limit: only ~2 KB total can be addressed around
  `gp` (minus alignment/safety margin). The current slot window is 64 KB
  and `libc-arm.lib` alone has about 5 KB of globals plus GOT entries;
  a general library set cannot fit. Only small libraries with a small
  state block could use it, and cross-library data must share the same
  anchor/offset map.
- the stock compiler/binutils check in this project did **not** emit
  `gp`-relative accesses for ordinary globals even with
  `-msmall-data-limit=8`; final linking with relaxation still left
  `auipc` PC-relative loads. The project uses `-mno-relax`, and
  `scl::reloc` performs no linker relaxation. Using this option would
  require explicit `%gp_rel` assembly / custom codegen / a link-time
  relaxation or rewrite step, plus a loader that understands the fixed
  `gp` offsets.

So option B is a possible **small-library-only** second RISC-V version,
not a drop-in route for general libraries or libc. It does not need a full
new compiler backend if the libraries are written/assembled for the
contract (for example, context structs passed/accessed through a helper
or hand-written accessors), but then it merges into option C for most
practical purposes.

## 7.5 RISC-V version option C: context-pointer / stateless libraries

The simplest portable approach on both ISAs is to make selected libraries
stateless by contract:

```c
/* No file-scope writable globals. All state arrives explicitly. */
int foo_step (foo_ctx_t* ctx, int x);
```

- The library code has no per-process `.data`/`.bss` addresses baked in;
  it can be linked/relocated once at a fixed flash address (code + rodata)
  and executed by every slot. Calls to fixed code/OS functions are
  PC-relative/`-mlong-calls` and function pointers/callbacks come from the
  caller's `ctx`; no GOT or data-base register is needed.
- On RISC-V this works with the stock compiler today (no `-shared`, no
  custom ABI): compile `-fno-pic -mno-relax`, ensure no writable globals
  (use `-fdata-sections`/inspection) and keep per-slot storage in the
  caller's `ctx`; relocation of code/rodata to one global flash extent is
  slot-independent. On ARM the same contract works too, independent of
  the ARM PIC option.
- This is not binary-compatible with existing `.lib` source that uses
  global variables; the API and sources must change. It is suitable for
  new libraries, pure algorithm/math functions with error/state structs,
  drivers that take a device/context pointer, etc. It is the best
  low-risk way to get single-copy code on RISC-V while the general custom
  RISC-V PIC ABI does not exist.

## 7.6 RISC-V version option D: keep per-slot units

The existing `-fno-pic` `scl::reloc` unit path can remain the RISC-V
version:

- no RISC-V toolchain or ABI work;
- correct C++ exceptions, callbacks, cycles, guests and all current
  libraries;
- up to one linked RISC-V code copy per live slot remains, while ARM can
  use its globally shared PIC version;
- the same source can still be built into both files: `name-arm.lib` as
  ARM PIC, `name-riscv.lib` as current non-PIC, or both current, or both
  shared once their methods exist.

This mixed-per-ISA outcome is a valid reading of "two versions": a
library has one version for each ISA, and each version has the PIC (or
non-PIC) implementation its ISA/toolchain can support. The OS should make
the difference visible, not assume identical sharing semantics.

## 7.7 Build, flavor marking and loader dispatch for two versions

If both PIC-shared and legacy per-slot libraries can exist, the loader
must know which flavor a `.lib` is before linking it:

1. **Build recipes.** `tests/rp2350-unix-mixt/libs/Makefile` already has
   separate ARM and RISC-V rules. Split the common `-fno-pic` part of
   `ELF_COMMON` so each ISA recipe can add its own PIC flags:
   - ARM PIC: `-fPIC -msingle-pic-base -mpic-register=r10
     -mno-pic-data-is-text-relative -mlong-calls` (not `-fno-pic`);
   - RISC-V PIC (future custom ABI): its own compiler/rewriter flags;
   - RISC-V current: existing `-fno-pic -mno-relax`;
   - context-pointer/stateless: non-PIC or PIC as applicable, with a
     build check/link-map assertion that no writable allocatable sections
     with per-slot addresses remain (except stack/ctx).
   Build each source into the ISA version(s) needed; both compilers are
   already invoked for both roots.
2. **Flavor metadata.** Put a small non-allocated ELF note/section in the
   library (for example `.unix.pic_abi`) carrying a version and flavor:
   ARM PIC/GOT-r10, RISC-V PIC/custom-base or small-GP, context-pointer
   shared, or legacy non-PIC. The OS's `elf_*` parser can read it from the
   `FK_LIBFILE` bytes; or store the same tag in the flash-store file
   entry. Do not rely on file name alone if both flavors can coexist in
   the same card directory: symbol lookup scans all `*-arm.lib` /
   `*-riscv.lib` and first-definition-wins would make duplicate exports
   between flavors ambiguous. Either (a) keep one flavor per library file
   name and migrate all files together, or (b) use a distinct naming
   convention / directory / manifest and teach the scanner to select the
   requested flavor. Whichever is chosen, the flavor is part of the flash
   key, and `lib ls` should print it.
3. **Loader dispatch.** The loader chooses by `e_machine` + flavor:
   - ARM PIC -> global `FK_LIBCODE` + r10 GOT/data loader path;
   - RISC-V custom base -> global code + RISC-V base/GOT path;
   - context-pointer/shared -> global code + no per-slot data/GOT (or
     only fixed rodata), slot state passed by app;
   - legacy -> current per-slot `FK_LIBUNIT` path.
   Shared code entries are keyed by ISA, flavor, files/dependencies and
   OS build; an ARM entry and a RISC-V entry never share a key or layout.
4. **Root and guest dispatch.** On the ARM root, ARM PIC libraries use
   `r10`; `rv_sup` guest RISC-V libraries use whatever RISC-V flavor is
   selected. On the RISC-V root, RISC-V native libraries use the selected
   RISC-V base/context method; `arm_sup` ARM guests use ARM `r10`.
   `arm_sup` and `rv_sup` each need their own register/context entry and
   runtime rebuild according to their ISA flavor. Native root thread
   entry sets the root ISA's base register (r10 on ARM, gp/s11 on RISC-V
   if that flavor is used); context switches save/restore the chosen
   register; guest mailbox headers carry whatever per-task state is not
   already in a standard saved register.
5. **Same-source two-build tests.** Build a small library source in both
   versions and verify:
   - ARM: generated code has `R_ARM_GOT_BREL`/no `.plt`; two slots have
     different GOT/data addresses but one flash code extent; callbacks and
     hard-float work; guest `arm_sup` works;
   - RISC-V custom-base: generated code uses the chosen base and fixed
     offsets; stock legacy or context-pointer version works without
     pretending it has a GOT; guest `rv_sup` works;
   - mixed card: ARM shared + RISC-V per-slot in the same OS build picks
     the right path per ISA without changing current RISC-V results.
   Host compile/readelf checks can validate flavor flags; board execution
   remains the user's test step.

## 7.8 Recommendation on the two-version approach

| If the goal is… | ARM version | RISC-V version |
|---|---|---|
| **Do the least risky thing now** | Keep per-slot `-fno-pic` | Keep per-slot `-fno-pic` |
| **Share code on ARM only** | ARM PIC/r10 + GOT loader + fixed-r10 ABI + store changes | Keep per-slot (option D), or context-pointer for selected new libs (option C) |
| **Share code on both ISAs for new/small libraries** | Context-pointer (C) or ARM PIC | Context-pointer (C) or limited small-GP (B) if ≤2 KB |
| **Share arbitrary existing libraries on both ISAs** | ARM PIC/r10 (Section 6) | Only with a custom RISC-V base-register PIC ABI (option A) and rebuilt toolchain libraries; stock toolchain cannot do it |

Thus the two-version model is explicitly supported by the current
per-ISA `.lib` split and is the recommended way to structure any future
work: choose the ARM method and the RISC-V method independently, document
which flavor each `.lib` uses, and do not force RISC-V to copy the ARM
GOT/PLT implementation.

# 8. SMMU-aliased shared libraries: fixed virtual data addresses per ASID

This chapter answers the question: **is there another technique, based on
the actual `libtlb_smmu` implementation, to make genuinely shared
libraries ("real" shared libraries: one code copy, per-process private
data)?** The answer is **yes, functionally**, and unlike the PIC design it
uses the existing SMMU rather than changing the instruction ABI. The
obstacle is performance and integration work, not whether the hardware
and SMMU can express it.

The technique is: keep the library's **code** in one shared flash copy as
before, but place its writable data/GOT at **fixed virtual addresses**
inside the SMMU's trap window (`0x60000000`–`0x6FFFFFFF`). Every process
has its own `tlb_space_t` (ASID) and maps those identical virtual
addresses to its own private physical pages using the actual
`tlb_mmap_in`/`TLB_MAP_FIXED`/CoW implementation. The code therefore sees
the same data addresses in every process, so it can even be **non-PIC**
and linked once; different physical frames per process are supplied by
the SMMU page tables.

## 8.1 What the actual `libtlb_smmu` provides for this

Source facts (not a hypothetical MMU):

- **Trap window and no execute:** `tlb_mpu.c` installs two ARMv8-M MPU
  regions over `0x60000000`–`0x6FFFFFFF` with `XN=1, AP=00`; `tlb_pmp_rv.c`
  installs locked no-access RISC-V PMP entries. `tlb_fault_dispatch`
  (ARM) only accepts data-access faults (`MMARVALID|DACCVIOL`); RISC-V
  `riscv_trap_exception_hook` only accepts load/store mcause 5/7.
  **Instruction fetch from VRAM is not handled; code cannot run there.**
  Code must remain in flash XIP (or direct SRAM/PSRAM), as today.
- **Per-process address spaces:** each process owns a `tlb_space_t`
  (`proc_slot_t::space`); `tlb_space_init` assigns a distinct 16-bit ASID
  and `tlb_uos_bind_thread` / guest RPC bind threads/tasks to it.
  `tlb_space_t` has on-demand L1 and VMA tables in PSRAM (not fixed SRAM
  arrays); `tlb_space_destroy` unmaps its pages, frees SRAM frames and
  swap slots, returns L1/L2/VMA tables and flushes its ASID.
- **Explicit-space mapping:** `tlb_mmap_in (tlb_space_t* sp, void* addr,
  size_t len, uint32_t prot, uint32_t flags, const void* be_or_ptr,
  uint32_t offset)` (`tlb_smmu/include/tlb_smmu/posix.h`,
  `tlb_vma.c`) creates a VMA in any process's space. `TLB_MAP_FIXED` maps
  at the exact virtual address, `TLB_MAP_PRIVATE | TLB_MAP_DIRECT` maps a
  read-only source pointer copy-on-write, `TLB_MAP_ANON | PRIVATE` gives
  demand-zero private pages, and `TLB_MAP_GUARD` reserves a trailing guard
  page. The mapping is **lazy**: `tlb_map_range_l` records only the VMA;
  L2 tables and PTEs are allocated on first fault (Linux demand paging),
  so an untouched library data range consumes no frames/L2 tables.
- **CoW and zero-fill behavior** (`tlb_core.c:tlb_touch_l`): for a
  `TLB_SRC_DIRECT` VMA with write protection, the PTE gets
  `TLB_PTE_COW`. First access copies the 4 KB source page into a private
  SRAM frame (`memcpy` from `vma->direct`); first write clears `COW` and
  turns the page into `TLB_SRC_ANON`; dirty pages later go to the
  PSRAM/SD swap tier on eviction. `TLB_SRC_ANON` pages are zero-filled on
  first page-in. There is no physical sharing after a private write.
- **Explicit-space kernel access:** `tlb_write (sp, va, src, len)` and
  `tlb_read (sp, va, dst, len)` (`tlb_core.c`) walk the same fault path
  with an explicit `tlb_space_t`; the loader can map and patch a
  process's fixed-VA pages before the process starts (kernel context, with
  the SMMU lock held internally). `tlb_protect_range` changes
  protection; `tlb_munmap_in`/`tlb_space_destroy` release mappings.
- **Software TLB, not hardware translation:** each core has 32
  ASID-tagged entries (`tlb_sets=16`, 2-way). It saves the L1→L2 walk on
  hits, but the CPU still takes an MPU/PMP fault on **every** load/store
  to VRAM; `fast_tlb_l`/`fast_tlb_rv_l` decode and emulate the access in
  software (`tlb_emulate.c`, `tlb_emulate_rv.c`). Measured native TLB hit
  is about **2.12 µs** (`docs/ABSTRACT.md`); a TLB miss walks page tables
  in PSRAM (~4 µs from the docs), and a resident page eviction/page-in can
  copy 4 KB to/from PSRAM (measured ~71 µs write / ~89 µs read) or SD
  (ms). `tlb_pin` only returns a physical pointer to the **kernel/DMA**;
  it does not let the CPU use the virtual address without trapping.
- **Guest path:** `arm_sup`/`rv_sup` trap guest VRAM accesses and RPC them
  to Core 0 (`RV_RPC_VMEM_READ/WRITE/AMO/LR/SC`); the Core 0 proxy calls
  `tlb_space_access(&p->space, ...)`. A guest library in the VRAM window
  therefore works through the same page tables, but every global access
  costs a guest trap plus a synchronous mailbox RPC plus Core 0's
  emulation — much slower than native.

## 8.2 How the layout works

### One global link per library, with fixed virtual data addresses

The key difference from Sections 4–7 is that the library's **data
addresses are made identical in every process**, instead of using a GOT
or a base register to indirect to per-slot addresses:

1. Choose a fixed virtual range for library data inside the private VRAM
   window, outside the top 1 MB global SHM region (`0x6FF00000`–
   `0x6FFFFFFF` reserved for `tlb_shm`). For example a dedicated
   `0x6F000000`–`0x6FEFFFFF` area (15 MB) or another reserved range below
   `0x6FF00000`; it must be reserved from the app auto-`mmap` allocator
   and checked against `MAP_FIXED`. **Implemented as this default range
   (`TLB_LIB_FIXED_BASE`/`SIZE`, `TLB_MAP_LIB`) in this `-share` copy;
   see 8.8.**
2. Link the library **once** for:
   - a single fixed flash code/rodata address (the extent where the global
     code entry will be written), and
   - fixed data addresses at the reserved VRAM range: `.data`,
     `.data.rel.ro`, `.bss`, `.got` (if used), C++ vtables/typeinfo, etc.
   `scl::reloc`'s existing two-area mechanism can be used with the data
   area's **run address** set to the fixed VRAM address while its staging
   buffer is in RAM/PSRAM; relocations are applied once with those fixed
   run addresses, then the code is written to the global flash extent and
   the relocated data image becomes a read-only **template** (one copy).
3. Because code and data run addresses are fixed across all slots, all
   code relocations are slot-independent:
   - ARM `-fno-pic -mlong-calls` absolute/PC-relative references to data
     resolve to the fixed VRAM VAs; `R_ARM_ABS32`/`TARGET1`/`REL32`/
     `THM_CALL`/`PREL31`/`TARGET2` in code and `.ARM.exidx`/`.ARM.extab`
     are fixed once;
   - RISC-V `-fno-pic -mcmodel=medany -mno-relax -msmall-data-limit=0`
     `auipc` pairs from flash (`0x10xxxxxx`) to VRAM (`0x60xxxxxx`) are
     within ±2 GB, and resolve once; `CALL_PLT`/branch/PCREL relocations
     target fixed flash code; no `GOT_HI20`/base register is required;
   - **no `r10`/`gp` reservation, no PIC compiler flag, no ABI change**,
     and prebuilt non-PIC objects (newlib/libm/libgcc) can in principle be
     linked once if their relocation types are already supported and they
     do not import app symbols.
4. At `exec` for a process that uses the library:
   - map the used library's fixed VAs in `p->space`:
     - initialized/writable pages (`data`, `.data.rel.ro`, typeinfo,
       vtables): `tlb_mmap_in (&p->space, fixed_va, len,
       TLB_PROT_READ|WRITE, TLB_MAP_FIXED | TLB_MAP_PRIVATE |
       TLB_MAP_DIRECT, template_ptr, offset)` — CoW from the shared
       read-only template (which can live in the global flash entry, read
       via XIP during page-in);
     - zero pages (`.bss`, unused GOT/BSS): `TLB_MAP_ANON | TLB_MAP_PRIVATE
       | TLB_MAP_FIXED` — demand-zero, no flash template needed;
     - read-only pages whose accesses still use VRAM: `TLB_PROT_READ` with
       `PRIVATE|DIRECT` (still page-in copies per process; no writable
       sharing);
   - patch per-process values with `tlb_write (&p->space, fixed_va, ...)`
     (for example the library's `__unix_sys` pointer, per-process GOT
     entries if a controlled import needs them, or any process-specific
     word that is not fixed); those writes create the private frame/page
     as needed;
   - per-process VMA table and L2 tables are allocated lazily by the
     SMMU; constructor/finalizer arrays and unwind ranges can remain in a
     small per-process header (as today) while pointing at shared fixed
     code addresses.
5. On process end, `tlb_space_destroy (&p->space)` releases all the
   library's private frames, swap slots, page tables and VMA table. The
   shared flash code entry and data template are retained until no slot
   uses them, like the global code cache entry of Section 6.

### What the code looks like and what is fast

- **Code fetch, branches, calls and `.rodata`** stay in direct flash XIP
  (or direct SRAM/PSRAM): **no trap** and no extra overhead compared with
  the current per-slot code. A library function with no global reads or
  writes runs at normal speed.
- **Writable globals, `.data.rel.ro`, typeinfo, vtables, GOT** live at
  fixed VRAM VAs: the first access page-ins a private 4 KB frame from the
  shared template (or demand-zero), and **every subsequent access still
  traps** because there is no hardware address translation; the software
  TLB only avoids the page-table walk, not the MPU/PMP fault and
  instruction emulation.
- **Stack/local variables** are in direct SRAM pool memory and fast; only
  data that has a fixed address in the VRAM library range is trapped.
- **No PIC indirection:** a non-PIC absolute reference to a global loads
  its address from flash code (or uses the PC-relative RISC-V
  `auipc` pair), then performs the actual load/store at the VRAM VA. That
  is **one** trap per global access. A PIC GOT-based access would add at
  least a GOT load trap (two traps per access), so if this technique is
  used, non-PIC fixed-VA linking is the cheaper form.

## 8.3 What is "real" shared libraries here — and what is not

**Yes, in the functional/ELF sense:**

- **One code copy** in flash serves all process slots and all apps of the
  same ISA/root that use the library; no `FK_LIBUNIT` per slot, no per-slot
  code relocation, no per-library code copies.
- **Per-process private state** is preserved: each process has its own
  VMA/PTE/frame for the fixed library data VAs, and CoW from the shared
  template means writes never leak to the template or another process.
- **Standard linking model:** code and data addresses are resolved once;
  library exports have fixed code/data VAs valid in every process; apps
  can link against them; function calls, callbacks passed as arguments,
  vtables, `.init_array`/`.fini_array` and C++ exception tables can be
  shared code; typeinfo/typeinfo pointers have the same virtual addresses
  in all processes (which actually simplifies RTTI identity compared with
  per-slot data copies).
- **Both ISAs and guest supervisors:** ARM and RISC-V layouts use the same
  SMMU APIs; native slots have native traps; guest tasks have the guest
  trap+RPC path; `libtlb_smmu` already uses the process's `p->space` for
  guest VMEM RPC.

**What is not true / limits:**

- **It is not fast for global-heavy libraries.** With ~2.1 µs native TLB
  hit per trapped access, a function that touches 10 writable globals adds
  ~20 µs; a library like libc/newlib (`printf`, `malloc`, stdio globals)
  touches hundreds/thousands of globals per call, making it milliseconds
  or worse; guests add a mailbox RPC per access. It is not a replacement
  for direct PSRAM library windows or PIC for hot libraries.
- **Code cannot execute from VRAM** (MPU `XN=1/AP=00`, PMP no permissions,
  ARM fault dispatch accepts only data `DACCVIOL`, RISC-V only mcause
  5/7). The SMMU does not turn VRAM into executable memory.
- **It uses SRAM frames / swap for library data.** Every touched 4 KB
  library data page in every process takes an SRAM frame (shared arena with
  TLB and process pool); dirty pages are evicted to PSRAM/SD swap, and page
  faults can evict other pages/frames. The shared initial template is one
  read-only flash image, but each process's first read/write copies it into
  its own frame (unless mapped global).
- **The instruction emulator is a subset.** ARM Thumb-2/RISC-V load/store,
  multiple, FPU and atomic forms are decoded by `tlb_emulate.c`/
  `tlb_emulate_rv.c`; an access instruction outside the emulator stops the
  app/system (`tlb_smmu: instruction not emulated`). Normal compiler
  generated global accesses are expected to be covered, but real
  library/C++ code must be tested on both ISAs; unaligned page-crossing
  accesses are handled by the access helper, with extra work.
- **App-importing libraries are still special.** A library that directly
  imports symbols defined by the app cannot be linked once for all apps
  unless those imports go through per-process memory/GOT entries or
  callbacks passed at run time. The existing rule remains: keep a library
  that imports app symbols per-app (or convert its imports to an explicit
  GOT/callback mechanism). Self-contained libraries, OS/supervisor
  imports, and shared-library-to-shared-library imports have fixed
  addresses and can be global.
- **No TLS:** `thread_local`/`__thread` still has no loader support; a
  per-process fixed VRAM data page would not implement per-thread TLS.
- **Per-process `__unix_sys` / guest API pointer:** `libunix` normally gets
  `__unix_sys` through the slot's `lib_hdr_t::sys` word. With fixed code
  and fixed data VAs, `__unix_sys` must be a fixed-VA word per process
  (patched by the loader via `tlb_write`), and for a guest the supervisor's
  API table pointer must be written there too (the current guest
  `lib_hdr_t::sys` mechanism gives the supervisor a per-slot directory;
  an SMMU variant needs a small bridge step to initialize that fixed
  word). This is integrable but must be explicit.
- **No hardware shared-data bypass / no pin shortcut:** `tlb_pin` gives a
  physical pointer for kernel/DMA, not a fast CPU access path;
  `sys_vread`/`sys_vwrite` only help apps that explicitly bulk-copy VRAM
  into local buffers, which generic compiled library code does not do.
- **Auto-VA allocator and fixed range:** `find_free_va_l` skips both the
  15 MB fixed shared-library window (`0x6F000000`–`0x6FEFFFFF`) and the top
  1 MB SHM (`0x6FF00000`–`0x6FFFFFFF`), so automatic `mmap` gets 240 MB of
  the 256 MB window; `tlb_mmap_in` rejects any mapping overlapping the
  fixed window unless `TLB_MAP_LIB` is set (and then requires it to lie
  inside), so app `MAP_FIXED` cannot alias it. Each process's VMA table is
  limited (85 VMAs, in PSRAM), L2 tables 256 in PSRAM (one L2 table per
  1 MB VA range per process); one library data range per 1 MB chunk keeps
  this small.

## 8.4 A `TLB_MAP_GLOBAL` variant for explicitly shared state

For completeness, the SMMU can also map data in the **global ASID-0
space** (`TLB_MAP_GLOBAL`, or the existing `tlb_shm_open` region
`0x6FF00000`–`0x6FFFFFFF`, 1 MB, 16 segments). A VMA in `G.global` is
visible at the same VA to all processes (private ASID page-table lookups
fall back to global PTEs when no private VMA/PTE matches). That gives one
physical data copy shared by all apps, which is *not* normal C/C++
shared-library semantics (globals would be shared between apps and need
locking/atomics) and is limited to the 1 MB SHM window / global mapping
policy. It is useful only for intentionally process-shared state/caches,
not for per-process globals; the per-ASID private CoW mapping of 8.2 is
the correct shared-library equivalent.

## 8.5 What it would take to implement

The core SMMU needs no new page-table algorithm; the existing
`tlb_mmap_in`/`tlb_write`/CoW/demand-zero/space-destroy APIs already
provide the mechanism. The OS/loader changes are analogous to, but smaller
in toolchain scope than, the PIC global-code design:

| Area | Change |
|---|---|
| Linker/loader | Link a shared library once at fixed flash code address and fixed VRAM data run addresses (`scl::reloc` extension or a new loader path); store relocated code + data template + fixed layout metadata in the global flash store entry; leave app-importing libs on per-app/per-slot path |
| Store/cache | Global library code kind keyed without slot (files/CRCs/deps/OS build/ISA); initial data template in flash; pin while any slot process uses it; eviction/`lib rm` drops bound apps; `lib ls` lists fixed VA/data size; legacy `FK_LIBUNIT` remains for fallback/app-importing libs |
| Process setup | Create/allocate `p->space` before mapping libraries (`proc_launch` currently calls `tlb_space_init` after `elf_load` linking); map fixed VMAs with `tlb_mmap_in(&p->space, fixed_va, ..., TLB_MAP_FIXED|... )`; patch `__unix_sys`/GOT words via `tlb_write`; reserve fixed VA range and reject/collide-check `MAP_FIXED`; update guest bridge/API initialization |
| App linking | Resolve global library exports to fixed code/data VAs (same values in every slot); app's own code/data remain per slot; per-app libraries/app-importing libraries remain as today; C++ metadata fixed and shared |
| Cleanup/unwind | `tlb_space_destroy` frees private pages; shared ARM exidx table registration/refcount (or per-process registration) and RISC-V frame-table registration lifetime for shared code; `lib_hdr` constructor/unwind/API header updates |
| Validation/tests | Verify all relocation types for real libc/C++ objects; verify Thumb/RV instr emulator coverage; measure trap cost/page-in/swap on native and guest; keep all existing `--all`, host gate, `mux.py`, `test-shell.py` behavior; check SMMU frame checks/poison stats |

This is still a substantial OS/store/loader change, but **no ARM/RISC-V
PIC compiler/ABI or runtime reserve-register work** is required, and the
existing non-PIC library toolchain/libraries (including prebuilt newlib,
libm, libgcc, subject to relocation coverage) could be reused functionally.

## 8.6 Cost comparison

| Property | SMMU-aliased fixed-VA data | ARM PIC/GOT + `r10` (Section 6) | Current per-slot `scl::reloc` |
|---|---|---|---|
| One flash code copy across slots | Yes | Yes (with redesign) | No (one unit per live slot, up to 16) |
| Private per-process library data | Yes: per-ASID CoW/demand-zero pages at same VA | Yes: direct PSRAM window per slot, GOT indirection | Yes: direct PSRAM window per slot |
| Compiler flags / ABI changes | **None** (normal `-fno-pic` flags; both ISAs) | `-fPIC` single-pic-base/r10, reserved-register ABI across OS/runtime/supervisor | None |
| Prebuilt newlib/libm/libgcc | Usable unchanged if relocations supported (but slow) | Must rebuild PIC + reserved-register runtime (or wrap) | Current per-slot objects work |
| App-importing libraries | Keep per-app or add per-process GOT/callbacks | GOT per slot handles imports | Linked with app |
| C++ RTTI/typeinfo addresses | Fixed VAs, shared template; conceptually simpler | Needs canonical/global vs per-slot metadata handling | Per-slot linked works |
| Native writable-global access | **~2.1 µs trap per access** (+ page-in/swap) | Extra GOT load + direct PSRAM data access (no trap) | Direct PSRAM/SRAM; fastest |
| Guest writable-global access | Guest trap + mailbox RPC + Core0 emulation per access (very slow) | Guest ABI/runtime changes | Direct PSRAM/SRAM per guest task |
| Memory per process | Frames for touched library pages; swap when dirty; PSRAM page tables; one shared flash template | 64 KB direct PSRAM window per slot + GOT/data | 64 KB direct PSRAM window per slot + data |
| Code/constants/stack speed | Normal flash/direct speed (no traps) | Normal flash/direct speed | Normal flash/direct speed |
| Implementation effort | Loader/store/space ordering + fixed-VA mapping; no toolchain rebuild | Loader GOT + ABI/runtime/supervisor/toolchain rebuild | Existing |

## 8.7 Verdict and when to use it

**Technically yes:** the actual `libtlb_smmu` implements per-space page
tables, ASIDs, fixed-address `tlb_mmap_in`, lazy demand zeroing and
copy-on-write from a direct template, plus explicit-space `tlb_write` and
space teardown. That is enough to give a shared library one code copy with
per-process private data at identical virtual addresses, using non-PIC
code on both ARM and RISC-V and even prebuilt libraries. It is a genuine
"real shared library" technique rather than a per-slot relink hack, and it
does not need SCL `scl::static` or a PIC ABI.

**But it is not a general replacement for direct memory/PIC:**

- every access to a library's writable data/GOT traps in software
  (~2.1 µs native best case; page faults/evictions/swap make it much
  worse; guests add RPC), so hot stateful libraries and libc/printf/C++
  exception-heavy paths are impractical;
- code still cannot execute from VRAM;
- it consumes SRAM frames/PSRAM swap and adds page-table/VMA bookkeeping;
- app-importing libraries need per-app handling or a GOT layer.

Where it makes sense to prototype or use:

1. **Cold/state-light shared libraries** used by several slots/apps
   (configuration, plugin logic, infrequent control paths) where one code
   copy and simple linking matter more than per-access speed: functions
   using only stack, constants and direct code/rodata run at normal speed;
   only their few static data accesses pay the trap.
2. **A compatibility/reference implementation** to prove "real shared
   libraries" on both ISAs without changing compiler ABI, perhaps with a
   tiny library and two slots on the board, measuring actual trap cost.
3. **Mixed workloads:** keep hot/stateful libraries on the current
   per-slot path or PIC, and build selected cold libraries in the fixed-VA
   SMMU flavor (with a flavor marker in the store/dispatch, like Section
   7.7).

Do **not** use it for `libc-*.lib`, `m-*.lib`, `printf`, `new`/`delete` or
C++ exception-heavy libraries as a performance solution, and do not
replace the current default until measurements/prototypes show a real
benefit. It is the only SMMU-based route that yields actual same-VA
private shared-library semantics; its cost is the software-emulated trap
on every writable-data access, not a lack of page-table functionality.

## 8.8 Implemented in this tree

The technique above is implemented in this copy
(`micro-os-tlb-smmu-code-reloc-dyn/`, branch
`micro-os-tlb-smmu-code-reloc-dyn`) on top of the dyn branch:

- **SMMU fixed-VA window:** `tlb_smmu/include/tlb_smmu/posix.h` defines
  `TLB_LIB_FIXED_BASE = 0x6F000000`, `TLB_LIB_FIXED_SIZE = 15 MB`,
  `TLB_LIB_FIXED_END = 0x6FF00000` (below the 1 MB named SHM) and
  `TLB_MAP_LIB` (bit 7). `tlb_vma.c` skips the range in the automatic
  VA allocator (`find_free_va_l`) and `tlb_mmap_in` rejects mappings
  overlapping it unless `TLB_MAP_LIB` is set (and then requires the range
  to be inside the window). Page `0x6F000000` is the per-process
  `__unix_sys` word; unit data starts at `0x6F001000`.
- **Flavor marker:** `tests/rp2350-unix-lite/apps/app_elf.ld` and
  `app_elf_eh.ld` keep a non-empty `.unix_share` section. The loader
  (`elf_has_section`, `lib_scan`'s `share[]`/`unit_share[]`) marks a unit
  for the fixed-VA path only when all its members are shared, marked,
  and every unit it imports from is marked too; app-importing or mixed
  units stay on the per-slot path, and the marker is ignored without the
  flash app store.
- **Global store entry:** `flash_kind_t::FK_LIBSHARE` (5), `reserved[0] =
  0`; `flash_obj_hdr` adds `share_va`, `share_bytes` and `has_lib_hdr`.
  `unit_get` links a marked unit once with its code at a fixed flash
  extent address and its data at `share_va` (allocated page-aligned by
  `share_va_alloc`, avoiding live entries), stores the page-aligned
  zero-padded initial data template in the extent and the export table
  with fixed addresses. Constructor/finalizer arrays in the header are
  absolute fixed VAs. The key includes member CRCs, dependency
  extents/generations, ISA, build id and the share flavor (no slot).
- **Process mapping:** `cache_setup` records the unit refs and adds the
  constructors/unwind ranges to `lib_hdr_t`; a cache entry whose only
  shared units are `FK_LIBSHARE` is global (`slot = 0`), with its header
  in the app's globals block when it has no per-slot unit. After
  `tlb_space_init`, `share_map_process` maps each unit's fixed data range
  with `tlb_mmap_in(&p->space, share_va, share_bytes, TLB_PROT_RW,
  TLB_MAP_FIXED | TLB_MAP_PRIVATE | TLB_MAP_DIRECT | TLB_MAP_LIB,
  template)`, maps the `__unix_sys` page with `TLB_MAP_ANON`, and writes
  the API table pointer with `tlb_write` (the OS table for a native app;
  `guest_sup_word(GUEST_SUP_API_PTR)` for a guest). `share_busy` keeps a
  unit while any process refs it; `tlb_space_destroy` releases its
  frames/swap/VMAs; `share_unref_all` releases refcounted ARM exidx
  registrations; `lib ls`, `lib rm`, eviction and drop cascades include
  the new kind.
- **Streaming relocation patch 0007:** `measure_split_set_no_init()`
  returns exact code/data/exidx sizes without copying sections; the sink
  path checks every chunk is contiguous and in ascending run-address order,
  carries 8 bytes across chunk boundaries for instruction/relocation edges,
  handles RISC-V `PCREL_HI20`/`LO12` pairs and `.ARM.exidx` sorting, and
  keeps `load_split_set_no_init()` unchanged for RAM loads and the fallback
  path. The OS uses it for `cache_build` and `unit_get`; exports are also
  streamed and large fixed-VA data can use a temporary staging block.
- **Fixtures and tests:** `tests/rp2350-unix-mixt/libs/shared/shc.c`
  carries the marker and exports `shc_sum`, `shc_bump`, `shc_addr`;
  `libs/shx.c` checks the fixed address and fresh state.
  `libs/libcppsh/src/widget.cpp` carries the same marker for the C++
  constructor/vtable/new fixture (`sh-cppsh-{arm,riscv}.elf`); the
  self-test and `test-shell.py` also spawn two different apps together on
  the same `shc` entry (`cb` + `shx` for each ISA). The boot
  self-test runs `shx-arm.elf`/`shx-riscv.elf` and `sb`/`cb` (mixed
  legacy + fixed-VA and per-app + fixed-VA), checks that `shc` has one
  global entry per ISA with a valid fixed VA and that apps using only
  fixed-VA units cache globally, and maps one shared unit in two fresh
  `tlb_space_t`s to prove private writes and an unchanged flash template.
  The host portability gate (`make -C tests/rp2350-unix-mixt/host test`)
  passes 42/42; both `arm` and `riscv` CMake presets build; board
  functional `--test` runs have been executed on this copy (no dedicated
  trap-cost timing benchmark yet).

**Also in this branch (separate from shared-library PIC):** the code-VMEM
slices 1–6 provide the portable executable-arena core
(`tlb_smmu/code_vmem.c`, header `tlb_smmu/include/tlb_smmu/code_vmem.h`,
host test `tests/code-vmem` with 191 checks covering allocator, fault state
machine, BUSY, LRU eviction/pin/can_evict, mixed ISA and CRC),
`code_arena_kb` layout (current `512`; `0` disables), OS callbacks/hooks, `codetest` and
`code [info|stats|limit|evict|reset]`, and the Flash-backed persistent
`UNIX_CODE_PAGED` native/guest path/fixtures (`tests/rp2350-unix-mixt/paged/`:
page-separated `paged.c` and normal libunix `paged_main.c`, per-page CRC
manifests in an `FK_APP` extent, SRAM staging, cached `code_base` reuse,
PSRAM `Cache Data` globals, resident/pinned fixed RO pages, RX trap-stub
page-in with LRU eviction/refill, guest `RV_RPC_CODE_FAULT`, kill/exit
cleanup; old PSRAM `paged_load` fallback). OS-decided dynamic process
admission is implemented up to `MAX_PROC_SLOTS = 16` (pool descriptors,
runtime library windows, decoupled guest tasks, optional `max_procs` cap
default 0). Other apps still use the Flash/PSRAM/SRAM paths; general
arbitrary-layout SCL page-aware loading, PSRAM/SD code stores and libraries
inside paged apps remain future work (`code-vmem-smmu.md` §3.1.3.1/§11).

**Remaining limits in this implementation:** the initial data image of
a marked unit still needs a temporary contiguous buffer for relocation; it
is staged in the process's 64 KB window when it fits and falls back to a
temporary PSRAM/SRAM block for larger data (the fixed-VA window itself is
15 MB); `.init_array`/`.fini_array` live at fixed VRAM VAs (so supervisors
read them through trapped accesses); a marked library that imports from a
legacy per-slot unit is downgraded to per-slot as a unit; and no hot/big
library (`libc`, libm, C++ exception-heavy code) has been converted or
benchmarked on the board yet. The performance limits of 8.3 and 8.6 still
apply unchanged.

# 9. What does *not* work well or remains unproven

- **`scl::static` as-is**: wrong memory model, hosted containers,
  ARM/ET_DYN only, patches main's GOT/`_reloc`, no slots or guests.
- **`xip-static` as-is**: per-module `r10` + call trampolines fragile for
  callbacks/vtables; flashes PLT slots needing prebind; ARM only; main
  PIE/symtab; fixed module registry/image arena; no multi-slot sharing.
- **RISC-V general PIC with the stock toolchain**: no `-shared`/`-pie`,
  no single-pic-base, local data PC-relative, GOT_HI20 PC-relative,
  prebuilt non-PIC libs. A compiler/ABI change (or a restricted
  GP-small-data/context-style rewrite, Section 7) is required; not a
  simple SCL loader task. The RISC-V library version can still be built
  per-slot or as context-pointer code without changing the ARM version.
- **SMMU/VRAM same-VA data**: functionally real shared libraries are
  possible with the actual SMMU (Section 8), but trap cost makes them
  unusable for hot/GOT/day-to-day globals; code cannot execute from VRAM.
  Use only for cold/state-light libraries or compatibility experiments.
- **Prebuilt newlib/libm/libgcc**: cannot be made PIC/reserved-register
  by changing only the library source Makefile; rebuilding toolchain
  libraries (or keeping those libraries per-slot) is mandatory.
- **C++ exceptions/RTTI**: even if the code compiles PIC, `.ARM.extab`
  typeinfo references, `.ARM.exidx` registration lifetime, virtual/typeinfo
  tables and runtime callback register preservation need a concrete
  scheme and tests. Our simple `-fPIC -shared` C++ check linking is not
  proof that the project's exception fixtures work with slot-shared code.
- **TLS and threads**: `thread_local` remains unsupported; per-thread
  `r10` must hold the same slot base for all threads of a process, which
  the OS can enforce, but any library relying on thread-local state still
  has no mechanism.
- **Static/stateful fallback**: libraries that cannot be rebuilt PIC (or
  third-party prebuilt objects) must stay on the current per-slot path,
  requiring either a mixed loader model (PIC global code + non-PIC per-slot
  units) or a rebuild of those libraries. A mixed model adds symbol
  kind/flavor rules (which library can be shared, which calls need a
  non-PIC path); do not assume all `.lib` files can automatically switch
  to the shared flavor.

# 10. Suggested work if the experiment is pursued

A staged plan minimises risk and produces useful go/no-go evidence:

1. **Baseline and guard (no behavior change).** Keep the current per-slot
   model and all existing tests passing. Add an analysis/README note and a
   compiler check in the build or test flow if desired. Do not modify
   `scl::reloc` semantics for existing non-PIC objects.
2. **Toolchain spike (ARM only, source-built small libraries).**
   Build a tiny pair of libraries (no globals, then one global, then
   cross-library call, then callback) with:
   `-fPIC -msingle-pic-base -mpic-register=r10 -mno-pic-data-is-text-relative
   -mlong-calls`; keep the app non-PIC with `-ffixed-r10`; verify generated
   code has only `R_ARM_GOT_BREL` code refs and no `.plt`; manually
   construct a per-slot GOT and data copy and run on QEMU/board. Check
   data, cross-calls, callbacks, hard-float arguments and a basic
   exception-free C++ vtable.
3. **Loader extension (freestanding, ARM).** Add `R_ARM_GOT_BREL`
   resolution and synthetic GOT allocation to a new path in
   `scl::reloc` (or a new SCL target), with separate global-code placement
   and per-slot data/GOT relocation. Start with source-built libraries
   only; keep the existing `load_split_set_no_init()` path unchanged for
   non-PIC.
4. **Global-code/flash-store prototype.** Add a global code cache entry keyed
   without slot, pinned across slots, with per-slot window state and a
   fixed GOT layout (start with a monolithic single-library or bundle
   test to avoid a global offset manifest). Verify cache hit/miss,
   eviction refusal while running, `lib rm`, and guest task on the arm_sup
   side.
5. **OS/ABI pass.** Rebuild kernel/apps/supervisors with the chosen fixed
   register, verify callback paths (`run_array`, `atexit`, C++ unwinder,
   `arm_sup`), context switches, interrupts and guest mailbox; add static
   checks/no-text-reloc validation.
6. **C++/RTTI decision.** Choose global canonical typeinfo+extab or per-slot
   exception metadata; test `cppeh`/`ehx` across libraries, throws/catches
   across shared code, `dynamic_cast` and destructors.
7. **Toolchain libraries.** Decide whether to rebuild newlib-nano/libm
   (and libgcc helpers as needed) with PIC + reserved-register flags, or
   leave `libc-*.lib`/`m-*.lib` on the per-slot path. Do not claim global
   sharing for `libc` until that is done and measured.
8. **RISC-V version (independent choice).** Pick one of the Section 7
   methods separately from ARM: keep per-slot units (option D); build
   selected new libraries as context-pointer/stateless code (C); use the
   restricted `gp` small-data form only where the ≤2 KB fit is acceptable
   (B); or, if general shared RISC-V libraries are required, prototype the
   custom base-register PIC ABI/rewriter and rebuild newlib/libm/libgcc
   for it (A). Do not wait for ARM and do not copy ARM's r10/relocation
   scheme into RISC-V.
9. **Two-version card/loader validation.** Add the flavor marker and
   loader dispatch from Section 7.7. Test a card containing an ARM PIC
   version and a RISC-V per-slot (or context-pointer) version in the same
   OS build, then both shared versions if the RISC-V ABI is implemented;
   check `lib ls`, `lib rm`, flash-store keys and guest paths.
10. **Optional SMMU-aliased fixed-VA prototype (Section 8).** Before any
    large change, try a tiny self-contained non-PIC library with one or
    two writable globals and no app imports: link it once with code at a
    fixed flash extent and data at fixed VRAM VAs; in `proc_launch`, after
    `tlb_space_init`, map `.data` via `tlb_mmap_in(... TLB_MAP_FIXED |
    TLB_MAP_PRIVATE | TLB_MAP_DIRECT, template)` and `.bss` via
    `TLB_MAP_ANON|PRIVATE|FIXED`; patch `__unix_sys` with `tlb_write`;
    run two slots on both roots and measure accesses/guest cost. Use this
    only to validate cold/state-light viability; do not move libc/hot
    libraries onto this path without measurements. **Implemented in
    this `-share` copy with the `.unix_share` marker, `FK_LIBSHARE`
    global store entry, fixed-VA mapping and tests; see 8.8 (host/build
    and board functional tests verified; trap timing still to be
    measured).**

Acceptance tests for any future implementation should include: two slots
running the same library concurrently with different globals; a library
importing app functions/data; cross-library calls/cycles; callbacks from
OS/runtime into a library; constructors/destructors order; C++ vtables,
RTTI and exceptions; hard-float calls (ARM); ARM guest on the RISC-V root
and RISC-V guest on the ARM root; cache hit/miss/eviction/`lib rm`; flash
write only at code provisioning; and a size/performance comparison against
the current per-slot units. For the SMMU-aliased variant also measure
native trap cost, guest RPC cost, page-in/swap and SRAM-frame pressure.
Test the ARM and RISC-V versions for their own chosen PIC/legacy flavors.
The analysis itself made no runtime changes and ran only host toolchain
checks; board functional tests for the implemented `-share` copy are noted in
§8.8.

# 11. Decision summary

| Question | Decision / recommendation |
|---|---|
| Keep one code copy per slot for now? | **Yes** for ordinary libraries on both ISAs; current `scl::reloc` per-slot units remain the default, while marked `.unix_share` cold/state-light libraries use the implemented global fixed-VA `FK_LIBSHARE` flavor (Section 8.8) |
| Use `scl::static` for global sharing? | **No**; wrong model (full RAM copy, main GOT patching, hosted containers, ARM/ET_DYN only) |
| Can ARM do it later? | **Yes, with a designed ABI and loader/store change**: single-pic-base `r10` (or `r9`), slot-wide GOT base with fixed offsets/monolithic bundle, extended `scl::reloc`/new loader, fixed-register invariant across OS/runtime/supervisor, per-slot GOT/data relocation, careful C++ metadata |
| Can RISC-V do it now? | **Not with the stock toolchain/standard PIC.** A separate RISC-V version can use: (A) a custom base-register GOT ABI (compiler/rewriter + rebuilt runtime; matches ARM capability), (B) limited `gp` small-data (±2 KB; not libc/general), (C) explicit context-pointer/stateless code (works today; source contract), or (D) stay per-slot (current model) |
| Two versions with different PIC methods? | **Yes.** `name-arm.lib` and `name-riscv.lib` are already independent builds; each ISA can have its own flags/loader/flash entry/register convention. Mark the flavor in each library (e.g. ELF note + store key) if PIC and legacy per-slot flavors coexist, and dispatch by `e_machine` + flavor. Code is still shared only within the same ISA/version/root build, never across ARM and RISC-V |
| Does the SMMU help? | **Yes, functionally, via a separate technique; no for speed.** VRAM is software-emulated for data only and code cannot run there. The real per-ASID `tlb_space_t`/`tlb_mmap_in` CoW implementation maps fixed library data VAs to private frames in every slot (Section 8), allowing non-PIC code to be linked once on both ISAs; this is implemented as the `.unix_share`/`FK_LIBSHARE` flavor (Section 8.8). Every writable-data access traps (~2.1 µs native TLB hit; guest RPC/more), so it is only for cold/state-light libraries or compatibility experiments, not libc/hot libraries |
| Narrow alternative? | **Stateless/context-pointer libraries** (no writable globals, state passed by pointer) can share code on both ISAs after source/API changes, but that is not the general `.lib` model; on RISC-V it is the least invasive sharing option |
| What must change if ARM pilot succeeds? | Build flags, loader relocation/GOT support, new global code store entry/key/pinning, export metadata, `lib_hdr_t`/guest mailbox, window/GOT budget, fixed-register runtime/supervisor rebuild, C++ exception/typeinfo policy, tests/benchmarks |
| What must change for a RISC-V shared version? | For general libraries: custom base-register PIC ABI/codegen + relocation/loader plugin + rebuilt newlib/libm/libgcc + runtime/supervisor register preservation; for small/stateless libraries: context-pointer or GP-small-data contract and build/loader flavor marker |
| What would the SMMU-aliased technique change? | Linker/store: one global link per library at fixed flash code + fixed VRAM data VAs and a shared read-only data template; loader: create/map fixed VMAs in `p->space` with `tlb_mmap_in(TLB_MAP_FIXED|PRIVATE|DIRECT/ANON)` and `tlb_write` patches after `tlb_space_init`; reserve fixed VA range; guest fixed `__unix_sys`/API pointer bridge; keep app-importing libs per-app; no PIC compiler/ABI change; performance measured before use. **Status in this `-share` copy: implemented for marked cold/state-light libraries (`FK_LIBSHARE`, `TLB_MAP_LIB`, `.unix_share`, tests); see 8.8** |
