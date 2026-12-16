---
title: "Full C++ apps: an ELF loader in the OS (design note)"
---

# 1. Status and goal

**Status: steps 1 and 2 are implemented** (Sections 16 and 17): native ARM
`.ELF` apps on the ARM root, with exceptions and RTTI. Step 1 passed on the
board (83 checks with 26 apps, CPPDEMO included); step 2 has been
tested under QEMU, not yet on the board. Since then **every ARM app is an
`.ELF`**, written as a normal C program (`main (argc, argv)`, `printf`)
with libunix, and the RISC-V root loads ARM `.ELF` apps as guests (C only):
Section 18, QEMU only so far. Steps 3 and 5 are still design. Every number marked *measured*
comes from the code or from builds with the project's compilers
(`xpacks/.bin`).

**Goal:** apps written in ordinary C++, with
- global variables, and global objects with constructors and destructors;
- `new` and `delete`;
- virtual functions;
- RTTI and exceptions, where the memory allows.

**Constraints chosen:**

1. **No packer and no host tool.** The app file is what the compiler and
   linker produce. All the work is done at `exec` time, by C/C++ code in
   the OS (`main.cpp` and the code it links).
2. **The app's data lives in its SRAM slot**, next to its code.
3. **The OS provides the C++ runtime:** `operator new` / `delete`, the
   `__cxa_*` functions and the unwinder are OS functions. Apps import them
   by name; they do not carry them.

The loader comes from SCL, the Shared-Code Loader in
`~/Documents/SCL-shared-new` (Section 4). Its `scl::reloc` model already does
almost all of this on this board, under µOS++ SMP.

# 2. Why C++ is limited today

An app today is a flat binary (`.BIN`). The loader in `proc_spawn`
(`tests/rp2350-unix-lite/main.cpp`) copies it into
`proc_slot_t::code[8192]` and jumps to `code + entry_offset`. Three things
are missing:

| Missing | Because | What breaks (measured, test builds) |
|---|---|---|
| a data segment | `apps/app.ld` discards `.data` and `.bss` | a global variable: `defined in discarded section '.bss'` |
| relocation | the binary is linked at 0 and runs at the slot's address, and nobody fixes the absolute addresses | vtables (`.data.rel.ro`, `R_ARM_ABS32`, reached through the GOT); `.init_array` |
| startup code | the loader jumps straight to `app_entry` | nobody runs `.init_array` (global constructors) |

On top of these, `operator new` / `delete` and the `__cxa_*` functions are
not linked (`-nostdlib`). An app also cannot define them itself, because
`operator new (size_t)` has no `sys` parameter and an app cannot keep `sys`
in a global.

So the flags in `new_app.md` (§2) exist only because of these three gaps.
Close the gaps and the flags can go.

# 3. The idea in one picture

```text
 PC (no extra tool)                    board, at exec MYAPP.ELF
 ------------------                    ---------------------------------------------
 g++ ... -r -o MYAPP.ELF              proc_spawn():
   (an ET_REL object: sections,          1. read the file into the slot's stack0
    symbols, relocations)                   (unused until the thread starts)
        |                                2. place every SHF_ALLOC section into the
        |  copy to the SD card              slot's image area; zero .bss
        +----------------------------->  3. resolve imports (_Znwj, __cxa_throw, ...)
                                            against the OS export table, by name
                                         4. apply the relocations
                                         5. find app_entry, .init_array, .fini_array,
                                            the unwind tables; register the tables
                                         6. start the process thread
                                       proc_trampoline() (in the process's thread):
                                         7. run .init_array (global constructors)
                                         8. app_entry (sys, arg)
                                         9. run .fini_array; unregister; free the slot
```

The ELF object *is* the format: it already holds the section sizes, the
symbol names and the relocation list. A packer would only rewrite them.

# 4. Where the loader comes from: SCL

`~/Documents/SCL-shared-new` (last commit `83dfa1b`, 2026-11-25) is a
source-only C++ library of ELF loaders for Cortex-M. Like µOS++, it is
INTERFACE CMake targets, with no `.a` files. Its examples in
`~/Documents/SCL-EXAMPLES-shared-new/pizero` run on **this board (Pi-Zero
RP2350, 2x Cortex-M33) under µOS++ III SMP**, 76 firmwares.

Its **`scl::reloc`** model is the one this design needs:

| What `scl::reloc` does | Why it fits |
|---|---|
| loads an `ET_REL` object (`-fno-pic -r`) into a RAM arena that the caller gives | the arena is the slot |
| copies only the `SHF_ALLOC` sections; `.bss` is zeroed, not stored in the file | data goes into the slot |
| resolves undefined symbols through a resolver the caller gives (`loader::symbol_source`, or a table built with `scl::symtab`) | imports come from the OS table |
| applies the ARM relocations; no GOT, no PLT, no `r10` | the app's code is plain code after loading |
| runs `.init_array`; registers the relocated `.ARM.exidx` with the unwinder (`dl_exidx_register`) | global constructors; exceptions |
| keeps no global state of its own ("Good" for RTOS *and* multi-core in `SCL-projects-analysis.md` §6.4) | 4 slots, 2 cores |
| calls `scl_loader_lock` / `scl_loader_unlock` (weak; must be recursive) and `scl_cache_clean_invalidate` | the OS provides them |

In the pizero examples, main already exports the C++ runtime by name to
loaded code: `malloc`, `free`, `_Znwj` (`operator new`), the `__cxa_*`
exception functions, `__gxx_personality_v0`, `__aeabi_unwind_cpp_pr0/1`,
`__dynamic_cast`, `__cxa_pure_virtual`
(`pizero/common/host-imports.cpp`, `kMainSymbols[]`). Its `cpp` example
(C++ classes, heap) and `cppeh` example (exceptions inside and across
libraries, RTTI, virtual classes) run with `reloc`.

**SCL is ARM only:** `place_module` refuses anything but `EM_ARM`
(`NOT_ARM32`). RISC-V needs a new relocation applier (Section 10).

# 5. The app file

An app becomes a relocatable ELF object, produced by the normal compiler
with `-r` (partial link). There's no `objcopy` and no `g_hdr`. One small
linker script, `apps/app_elf.ld`, only merges sections; step 1 found it
necessary (Section 16).

| | ARM | RISC-V |
|---|---|---|
| compile + link | `arm-none-eabi-g++ -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 -Os -ffreestanding -fno-pic -mlong-calls -r -nostdlib` | `riscv-none-elf-g++ -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 -Os -ffreestanding -fno-pic -mcmodel=medany -mno-relax -r -nostdlib` |
| file | `MYAPP.ELF` (8.3 name) | `MYAPP-RV.ELF` |
| entry | the symbol `app_entry` (same signature as today) | same |

- **`-mlong-calls`** (ARM): calls to OS functions then go through a literal
  word (`R_ARM_ABS32`), so they reach any address. SCL builds its `reloc`
  fixtures this way.
- **`-mno-relax`** (RISC-V): without it, the object keeps `R_RISCV_RELAX`,
  `R_RISCV_RVC_BRANCH` and `R_RISCV_RVC_JUMP`. Then the loader would have to
  shrink code like a linker (measured, Section 10).
- **libgcc stays in the app** (decided). Today the RISC-V
  apps link `-lgcc` (soft float); with `-r`, `-lgcc` still pulls the needed
  members into the object.
  - **Exporting it from the OS would be smaller:** the soft-float code
    would exist once. It is not small: `OPER-RV.BIN` is 3,240 B against
    380 B for `OPER.BIN` (measured), almost all of it `__addsf3` /
    `__mulsf3`.
  - **But it works only for native RISC-V apps.** On the ARM root a RISC-V
    app is a guest and its imports come from `rv_sup`, which uses 2,932 B
    of a 4 KB region and has no room for it. An app without libgcc would run
    on one root only.
  - **Kept in the app,** the same `.ELF` runs on both roots, the OS is not
    touched, and about 3 KB fits easily in a 24 KB slot.
- **The file extension is `.ELF`** (decided): `MYAPP.ELF`, `MYAPP-RV.ELF`.
- **`exec` tells the formats apart by the first bytes:** `\x7fELF` means the
  new loader, `UPIC` / `URV3` the flat binary as today. Old `.BIN` files keep
  working unchanged.

**Size, measured.** The test module was one C++ file with a global object
(constructor and destructor), `.data`, `.bss`, two classes with virtual
functions, and `new` / `delete`:

| | ARM | RISC-V |
|---|---|---|
| without exceptions | 3,676 B | 4,144 B |
| with one `try` / `catch` | 6,292 B | 6,280 B |

The file is bigger than what lands in the slot: the symbol table, the
strings and the relocations are read during the load and then dropped.

# 6. Loading, step by step (`proc_spawn`)

1. **Read the file into `p->stack0`.** That's 16 KB per slot, unused until
   the process thread starts, for native and guest apps alike. So the load
   needs no extra memory, and the file limit is 16 KB.
2. **Check the ELF:** `ET_REL`, and `e_machine` matching the slot:
   - ARM root: `EM_ARM` runs native, `EM_RISCV` runs as a guest on Core 1;
   - RISC-V root: the other way round.
3. **Place** every `SHF_ALLOC` section into `p->image` (Section 8), each with
   its alignment; zero the `SHT_NOBITS` ones (`.bss`). This is
   `reloc::place_module`.
4. **Resolve and relocate:** each undefined symbol is looked up in the
   export table (Section 7). For a guest app, that's the guest supervisor's
   table (Section 9). A missing name fails the `exec` and prints the name;
   SCL already logs `[scl] unresolved import: <name>`.
5. **Record** in `proc_slot_t`:
   - the address of `app_entry`;
   - the ranges of `.init_array` and `.fini_array`;
   - the unwind tables: `.ARM.exidx` on ARM, `.eh_frame` on RISC-V;
   - where the heap starts: the first byte after the last section.

   `reloc::sym()` reads the symbol table from the file, so it has to run
   now, while the file is still in `stack0`.
6. **Register the unwind tables** (native apps): `dl_exidx_register` on ARM,
   `__register_frame_info` on RISC-V.
7. **Synchronise the instruction stream** (`cpu_sync_i()`, as today), then
   start the thread. The RP2350 has no cache in front of SRAM, so no cache
   cleaning is needed. SCL's `scl_cache_*` hooks stay barriers only.

**Constructors are *not* run by the loader** (an SCL change, Section 11).
`reloc::load` runs `.init_array` itself, on the thread that loads, which is
the shell. Here that would be wrong twice:
- `operator new` inside a constructor would not know which process it
  belongs to (Section 8);
- a guest app's constructors are code of the other ISA, so the OS cannot
  call them at all.

# 7. What the OS exports

There is one table per root, built into `main.cpp`: `{name, address}`
pairs, like `kMainSymbols[]` in SCL's pizero examples.
`scl::symtab::build_blob()` turns it into a hashed view at boot. The table
only grows; adding a name does not break old apps.

| Group | Names (ARM spelling; RISC-V uses the same C++ names) | Notes |
|---|---|---|
| allocation | `_Znwj`, `_Znaj`, `_ZdlPv`, `_ZdlPvj`, `_ZdaPv`, `_ZdaPvj`, the `std::nothrow` forms, `malloc`, `free`, `calloc`, `realloc` | all on the **process heap** (Section 8) |
| compiler helpers | `memcpy`, `memset`, `memmove`, `memcmp`; ARM `__aeabi_memcpy*`, `__aeabi_memset*`, `__aeabi_memclr*` | GCC emits these by itself, e.g. `memset` for a value-initialised object (the error OPER hit) |
| C++ ABI | `__cxa_pure_virtual`, `__cxa_deleted_virtual`, `__cxa_guard_acquire/release/abort` (only if apps drop `-fno-threadsafe-statics`) | |
| exceptions | `__cxa_allocate_exception`, `__cxa_free_exception`, `__cxa_throw`, `__cxa_rethrow`, `__cxa_begin_catch`, `__cxa_end_catch`, `__gxx_personality_v0`; ARM: `__cxa_end_cleanup`, `__aeabi_unwind_cpp_pr0/1/2`; RISC-V: `_Unwind_Resume` | the unwinder is linked once, in the OS |
| RTTI | `__dynamic_cast`, the type-info vtables (`_ZTVN10__cxxabiv117__class_type_infoE`, `..._si_class_...`, `..._vmi_class_...`), the type infos of fundamental types (`_ZTIi`, ...) | measured: a `catch (int)` imports `_ZTIi` |
| the OS API | today's `sys` table stays the same: `app_entry (const unix_api_t* sys, uint32_t arg)` | the C++ runtime is extra; nothing in the app ABI changes |

The test module imported exactly this (measured, `nm -u`):
- without exceptions: `_Znwj`, `_ZdlPvj`, `os_put`;
- with them, also: `__cxa_allocate_exception`, `__cxa_begin_catch`,
  `__cxa_end_catch`, `__cxa_throw`, `__gxx_personality_v0`, `_ZTIi`; on ARM
  also `__cxa_end_cleanup`, on RISC-V `_Unwind_Resume`.

# 8. The slot: code, data and heap

**Today (measured):** `s_procs` is 124,672 B, which is 4 slots of 31,168 B:

| field | size |
|---|---|
| `code[8192]` | 8 KB |
| `stack0` | 16 KB |
| `stack1` | 4 KB |
| bookkeeping | about 2.4 KB |

**Proposed:** `code[8192]` becomes `image[kAppImageBytes]`, one area per
slot:

```text
 p->image                                                     p->image + kAppImageBytes
 | .text  .rodata  .data.rel.ro  .init/.fini_array  .ARM.exidx  .data  .bss | heap ->        |
 |<------------- placed by the loader, in the file's order --------------->|<- process heap ->|
```

- **Old `.BIN` apps** use `image` exactly like `code` today.
- **The heap is the rest of the slot.** The OS's `operator new` finds the
  process from the calling thread (`current_proc()`, which exists today), and
  allocates from that slot's heap with a small first-fit allocator. It locks
  per slot, because a process's two threads share the heap.
- **At exit there's nothing to free one by one:** the slot is reused whole,
  so a leak in an app cannot leak the OS.
- **Constructors run in the process's own thread** (step 7 in Section 3), so
  their `new` goes to the right heap.

**SRAM budget (measured from the build maps):**

| Root | Free SRAM after the OS |
|---|---|
| ARM (`unix.ld`) | `0x20060F38`–`0x2007E000` = **118,984 B**, unused (the µOS++ heap is a fixed 16 KB `.heap`) |
| RISC-V (`unix_rv.ld`) | `0x20061ED0`–`0x2007C000` = **106,800 B**, and this *is* the µOS++ heap (`_Heap_Limit` = end of RAM), used by `new thread` and others |

| `kAppImageBytes` | extra SRAM (4 slots) | ARM free after | RISC-V µOS++ heap after |
|---|---|---|---|
| 8 KB (today) | 0 | 116 KB | 104 KB |
| 16 KB | 32 KB | 84 KB | 72 KB |
| 24 KB | 64 KB | 52 KB | 40 KB |
| 32 KB | 96 KB | 20 KB | 8 KB, too little |

**Decided: 24 KB.**
- **Why not 32 KB:** it would leave the RISC-V root about 8.5 KB of µOS++
  heap, and that heap's real use has not been measured.
- **Why 24 KB is enough:** the biggest app today fits in 8 KB, so 24 KB
  leaves about 12 to 16 KB of slot heap per process for objects.

It is a CMake option, `APP_IMAGE_KB` (default 24), so it can change without
touching code: for example 32 KB on the ARM root only, or after measuring
the RISC-V heap's high-water mark over SWD. Big
data still belongs in virtual memory (`sys->vmalloc`, `mmap`); the slot heap
is for objects.

# 9. Guest apps (the other ISA, on Core 1)

A guest app's code is of the other ISA, so:

- **The loader still runs on the root**, in `proc_spawn`. Relocation is
  pure data work, so a RISC-V OS can relocate an ARM object and the other
  way round. The loader must handle both `EM_ARM` and `EM_RISCV`, whatever
  the root is.
- **Imports resolve against the guest supervisor, not the OS.** The OS's
  functions are code of the root ISA; Core 1 cannot call them. Each
  supervisor (`rv_sup`, `arm_sup`) therefore needs its own small export
  table:
  - `new` / `delete` (decided): a small first-fit allocator **inside the
    supervisor**, on the slot's heap. The OS passes the heap range in
    `rv_task_slot_t`. No call goes to the OS, so allocation does not
    disturb it. The allocator is a few hundred bytes: it fits in `rv_sup`'s
    4 KB region (2,932 B used) and in `arm_sup`'s 12 KB (4,092 B used);
  - `memcpy`, `memset` and the other compiler helpers;
  - `__cxa_pure_virtual`.

  The OS build links the supervisor, so the table's addresses are known
  then. The table can sit at a fixed offset in the supervisor image, without
  a host tool.
- **The supervisor runs `.init_array` and `.fini_array`** on Core 1, around
  `app_entry`. The OS passes the two ranges in `rv_task_slot_t`, next to
  `code_addr` and `entry_off`.
- **Exceptions in guest apps: not in the first steps.** Measured supervisor
  sizes:

  | Supervisor | Uses | Region |
  |---|---|---|
  | `rv_sup` | 2,932 B | 4 KB (`0x2007E000`) |
  | `arm_sup` | 4,092 B | 12 KB (`0x2007C000`) |

  An unwinder plus a personality routine does not fit in `rv_sup`'s region.
  Guest apps build with `-fno-exceptions` until the supervisor regions grow,
  or the guest unwinder runs from flash (open question).

Native apps don't change in any of this; it's only the guest path.

# 10. RISC-V: what the new applier must handle

SCL has no RISC-V. The relocation types in the test module, built `-r` with
the project's RISC-V compiler (measured, `readelf -r`):

| Build | Relocation types |
|---|---|
| `-mno-relax`, no exceptions | `R_RISCV_32`, `R_RISCV_CALL_PLT`, `R_RISCV_PCREL_HI20`, `R_RISCV_PCREL_LO12_I`, `R_RISCV_PCREL_LO12_S` |
| `-mno-relax`, exceptions | the 5 above, plus `R_RISCV_32_PCREL`, `R_RISCV_ADD32`, `R_RISCV_SUB32`, `R_RISCV_SET8`, `R_RISCV_SUB8` (in `.eh_frame` and `.gcc_except_table`) |
| relaxation left on | adds `R_RISCV_RELAX`, `R_RISCV_RVC_BRANCH`, `R_RISCV_RVC_JUMP`: rejected, build with `-mno-relax` |

For comparison, ARM (measured):

| Build | Relocation types |
|---|---|
| no exceptions | `R_ARM_ABS32`, `R_ARM_TARGET1` |
| exceptions | adds `R_ARM_PREL31`, `R_ARM_TARGET2` |

SCL handles these; its `cppeh` example covers them.

One RISC-V detail: a `PCREL_LO12_*` relocation points at the label of its
`PCREL_HI20` partner, not at the target. The applier has to find the
partner relocation at that address and reuse its value.

RISC-V unwinding uses DWARF `.eh_frame`. The loader registers it with
libgcc's `__register_frame_info` at load, and `__deregister_frame_info` at
exit.

Proposed home: a `reloc-rv` model in SCL, with the same `place_module` /
`sym` / resolver parts and a RISC-V `apply`.

# 11. Changes needed in SCL (small, to the user's own library)

1. **`load` without running constructors**, plus exported helpers that give
   the `.init_array` / `.fini_array` ranges. Today `load` always calls
   `run_ctors`.
2. **Unload support:** `dl_exidx_unregister` at exit already exists. Check
   that the exidx registry (`src/port/unwind-find-exidx.c`) has room for 4
   apps at once; today a full registry is a silent no-op.
3. **Building for RISC-V:** on the RISC-V root, the ARM `reloc` code must
   compile for a RISC-V host, to load ARM guests. It's portable C++ (byte
   loads and stores), but the exidx registration there belongs to the guest
   supervisor, not the OS. *To verify by building.*
4. **The RISC-V applier** (Section 10).
5. **The lock hooks:** strong `scl_loader_lock` / `scl_loader_unlock` in the
   OS, on a recursive µOS++ mutex, as `RTOS-MULTICORE.md` requires.

# 12. Concurrency (from SCL's RTOS / multi-core analysis, applied here)

- **One loader context at a time:** `proc_spawn` already takes `s_fs_mtx` to
  read; the SCL lock covers placing and relocating. Loads into different
  slots don't share memory.
- **No unload while code runs:** a process's slot is reused only after all
  its threads ended (today's `done` / `worker_done` flags). The unwind
  registration is removed at that point, before the slot is reused.
- **The unwinder's table list is shared by both cores:** register and
  unregister it under the loader lock. A `throw` on the other core reads it.
- **No lazy binding:** `reloc` binds everything at load, so no loader code
  runs after the load (SCL analysis §6.6).

# 13. What C++ then allows

| Feature | Native apps | Guest apps | Notes |
|---|---|---|---|
| global variables, `.data` / `.bss` | yes | yes | in the slot |
| global constructors / destructors | yes | yes | run in the process thread (native) or by the supervisor (guest) |
| virtual functions | yes | yes | vtables relocated |
| `new` / `delete` | yes | yes | slot heap |
| placement new | yes | yes | |
| RTTI | yes (`-frtti`) | yes, if the supervisor exports `__dynamic_cast` and the type-info vtables | |
| exceptions | yes (`-fexceptions`) | no, at first (Section 9) | unwinder in the OS; the app carries only its tables |
| function-local statics | yes | yes | `-fno-threadsafe-statics` can stay, or the OS exports the guards |
| `thread_local` | no | no | needs TLS support; SCL has it only in `scl::static` |
| standard library | header-only parts, plus what the OS exports | same | no `iostream`, no `std::string` unless the OS exports its allocator-backed parts |

# 14. Steps

1. **ARM root, native ARM C++ apps, no exceptions.** Bring in SCL (cloned by
   `scripts/clone-deps.sh`, like µOS++)
   (`scl::reloc`), add the export table, the `image` area with its heap, the
   `ELF` branch in `proc_spawn`, and `.init_array` / `.fini_array` in
   `proc_trampoline`. Example: CPPDEMO, with global objects, virtual calls and
   `new`. **Done** (Section 16).
2. **Exceptions and RTTI for native ARM apps:** export the `__cxa_*` group;
   register `.ARM.exidx`. Example: CPPEH. **Done** (Section 17).
3. **RISC-V applier:** native apps on the RISC-V root, and RISC-V guests on
   the ARM root (supervisor export table, constructors on Core 1).
4. **ARM guests on the RISC-V root** (SCL's ARM code built for RISC-V).
   **Done for C apps** (Section 18): libunix apps import nothing, so they
   need no supervisor export table. C++ guests still need it.
5. **Guest exceptions**, if the supervisor regions are grown.

# 15. Decisions

All taken; implementation can start with step 1 (Section 14).

| Question | Decision |
|---|---|
| slot image size (`kAppImageBytes`) | **24 KB**, CMake option `APP_IMAGE_KB` (Section 8) |
| how SCL comes in | **cloned** by `scripts/clone-deps.sh` into `build/xpacks`, like µOS++, from `https://github.com/dan-maio/SCL-shared-new` (the same `UOS_GIT_BASE` as µOS++; checked: its HEAD is `83dfa1b`, the commit this note was written against). It is the fork with the RTOS / multi-core hooks (`scl_loader_lock`, cache hooks). Any patches go in `patches/` |
| libgcc for RISC-V soft float | **in the app** (`-lgcc` with `-r`), so one `.ELF` runs on both roots (Section 5) |
| guest `new` / `delete` | **in the guest supervisor**, on the slot heap; nothing goes to the OS (Section 9) |
| file extension | **`.ELF`**; `exec` still checks the magic, so old `.BIN` files keep working |

# 16. Step 1, as implemented

Native ARM `.ELF` apps on the ARM root, without exceptions or RTTI. In the
folder `micro-os-tlb-smmu-elf`, branch `micro-os-tlb-smmu-elf`.

**What was done:**

| Part | Where |
|---|---|
| SCL cloned with its `common-elf-reader` submodule; one patch: `reloc::load_no_init()` (load without running constructors) and `reloc::section_ranges()` (where `.init_array` / `.fini_array` are) | `scripts/clone-deps.sh`, `patches/SCL-shared-new/0001-...patch` |
| `scl::reloc` linked into the ARM root only (`ELF_APPS`); `APP_IMAGE_KB` option, 24 | `CMakeLists.txt` |
| `proc_slot_t::image[24 KB]` replaces `code[8192]`; new fields for `.init_array` / `.fini_array`, the heap and the `atexit` list | `main.cpp` |
| `exec` reads every app into `stack0` first (so every app file is at most 16,383 B), then copies a `.BIN` into `image` or loads an `.ELF` with `elf_load()` | `main.cpp`, `proc_spawn` |
| the exports (`g_app_exports[]`): `new` / `delete` forms, `malloc` & co., `__aeabi_atexit` / `__cxa_atexit` / `atexit`, `__dso_handle`, `__cxa_guard_*`, `__cxa_pure_virtual`, memory helpers | `main.cpp` |
| a first-fit heap per slot; constructors and destructors run in `proc_trampoline` | `main.cpp` |
| strong `scl_loader_lock` / `unlock` (recursive µOS++ mutex) and `scl_log_*` (to the shell) | `main.cpp` |
| example app and a self-test group (2 checks) | `tests/rp2350-unix-mixt/cppdemo/`, `main.cpp` |

**Found while implementing:**

- **The 48-section limit.** CPPDEMO as plain `-r` had 60 sections, because
  C++ makes a section, a relocation section and a group for each inline
  function and vtable. SCL's `MAX_SECTIONS` is 48, so the load failed with
  `BAD_SECTION`. The fix is in the build: `-Wl,--force-group-allocation`
  dissolves the groups, and `apps/app_elf.ld` merges the sections. That
  gives 14 sections whatever the app's size, and the file shrank from
  7,452 to 4,272 B. Raising `MAX_SECTIONS` would only move the limit.
- **SCL's `common-elf-reader` is a git submodule**
  (`dan-maio/elf32_read_parse-new`): the clone needs
  `--recurse-submodules`.
- **The swap check failed on the board with no apps** (`./shell.sh --root
  arm`, 15 pass / 1 fail). "live dual-core microSD swap exercised" needs a
  VMEM app to have run, and was unconditional since the app selection
  (`12ef7e5`). It now runs only after the "3-app spawn" or "4-app mix"
  group, and is skipped otherwise. The same flaw is in `micro-os-tlb-smmu`.
- **GCC 15 folds the comparison of a deleted pointer** (a first heap test,
  `a == b` after `delete[] a`, came out false). The heap is now tested by
  400 KB of 4 KB `new[]` / `delete[]` through a 23 KB heap.

**Measured:**

| | ARM root | RISC-V root |
|---|---|---|
| 4 slots (`s_procs`) | 190,848 B (was 124,672) | same |
| SRAM left | 54,416 B above the stack | µOS++ heap 41,264 B |
| CPPDEMO | 4,272 B file, about 1.1 KB placed, 23,408 B heap | not loadable yet |

**Tests run:**

- **QEMU harness.** The loader block of `main.cpp`, cut out of the file
  unchanged, was built with SCL for QEMU's Cortex-M33 board
  (`mps2-an505`), with stand-ins for µOS++. It loaded and ran
  `CPPDEMO.ELF`:
  - all 11 of the app's checks passed;
  - both destructors ran;
  - the `atexit` list was empty after the run, and the heap lock balanced.
- **Error paths, in the same harness:**
  - an unknown import gives `[scl] unresolved import: not_in_the_os` and
    `an import the OS does not export`;
  - a linked executable gives `not a relocatable object (build it with
    -r)`.
- **Builds:** both roots build with all 26 apps. `CPPDEMO.ELF` is in the
  seed table of both.
- **On the board** (ARM root, `--all`, 26 apps): `checks 83 pass / 0 fail
  / 0 skipped`, `RESULT: PASS`, CPPDEMO included. The first run without
  apps found an older flaw: the microSD swap check needed a VMEM app and
  failed without one; it is now skipped then.

# 17. Step 2, as implemented

**What was done:**

- **`tests/rp2350-unix-mixt/cppeh/`:** CPPEH (`CPPEH.ELF`, 5,444 B), built
  like CPPDEMO with `-fexceptions -frtti`. It checks throw / catch, a throw
  through 6 frames with destructors, rethrow, `catch (...)`, an exception in
  a constructor under `new`, `std::exception`, `dynamic_cast` and `typeid`.
- **Export table:** `APP_RT_SYMBOLS` in `main.cpp` adds 56 names:
  - the `__cxa_*` throw / catch functions and `std::terminate`;
  - the personality routines and `_Unwind_Resume`;
  - `__dynamic_cast` and the type-info class vtables;
  - the `type_info` of the fundamental types;
  - `std::exception`, `std::bad_alloc`, `std::bad_cast` and
    `std::bad_typeid`.

  Each is declared by its linker name, so the linker pulls it from libsupc++
  or libgcc.
- **The full `libsupc++`:** CMake links it by path on the ARM root.
- **Three parts replaced in `main.cpp`:** the linker then leaves their
  libsupc++ objects out (`eh_globals.o`, `eh_alloc.o`, `eh_term_handler.o`).
  - `__cxa_get_globals(_fast)`: one 12-byte state per app thread
    (`proc_slot_t::eh_globals`), cleared at `exec`;
  - `__cxa_allocate_exception` / `__cxa_free_exception`: on the process
    heap. The header before each object is the ABI's
    `__cxa_refcounted_exception`, 128 B; a `static_assert` checks it from
    the ABI layout and `<unwind.h>`;
  - `__cxxabiv1::__terminate_handler`: `app_fatal`, so an uncaught
    exception ends only the app thread.
- **SCL patch 0002:** `module::used` is now the real end of what the loader
  put in the arena.

**Findings:**

- **The newlib nano `libsupc++` cannot throw.** It is built without unwind
  tables: `__cxa_throw` has none, so the unwinder stops in it and calls
  `std::terminate`. Hence the full `libsupc++`.
- **SCL's `module::used` was short.** It counted only the section sizes:
  no alignment padding, and not the sorted `.ARM.exidx` table that
  `register_unwind()` writes after the sections. The slot heap began on top
  of that table, and its first block header overwrote the first entry, so
  the first throw failed. Fixed in SCL (patch 0002); the heap is 72 B
  smaller for CPPEH.
- **libsupc++ has one exception state for the whole system** (newlib has no
  threads), and allocates exception objects with the OS `malloc`. Both are
  replaced (above).
- **The default terminate handler** (verbose) would pull in the demangler.
  The OS's own handler keeps it out.

**Measured:**

| | ARM root |
|---|---|
| Flash (text) | 110,700 B, was 96,492 (+14,208: the unwinder and C++ runtime) |
| SRAM | +20 B (`.data` +8, `.bss` +12); `eh_globals` fits in the slots' padding |
| CPPEH | 5,444 B file (5,056 B stripped), 16 sections (14 stripped), 22,848 B heap |
| OS heap at boot | 0 B (libsupc++'s emergency pool is not linked) |

**Tests run (QEMU, the loader block of `main.cpp` unchanged):**

- CPPEH: all 9 checks pass. Afterwards the thread's exception state is
  clear, the shared state is untouched, and the whole heap is free again.
- An app with an uncaught `throw`: `fatal: uncaught C++ exception
  (std::terminate)`, and only its thread ends.
- CPPDEMO: still passes.
- Both roots build with all 27 apps. Both SCL patches apply to a fresh
  clone.
- **Not run yet:** the board. The expected totals:

  | Image | ARM root | RISC-V root |
  |---|---|---|
  | `--all` (27 apps) | 86 | 82 + 4 skipped |
  | 16 built-in apps | 71 + 4 skipped | 71 + 4 skipped |
  | no apps | 15, 44 skipped | 15, 44 skipped |

  Since then the self-test has one more check (`rm *.tmp`, the shell's
  wildcard `rm`): add 1 to each pass count (`--all` on the ARM root: 87).

**After step 2: stripped `.ELF` files.** The app Makefiles now run
`objcopy --strip-unneeded -R .comment -R .ARM.attributes` after the link.
That removes the symbols no relocation names and the two notes. The
loader needs the rest: the imports, `app_entry`, and the symbols the
relocations use (C++ vtables, type-info and inline functions are named by
relocations, so they stay).

| | full | stripped | gain |
|---|---|---|---|
| CPPDEMO | 4,272 B, 86 symbols | 3,748 B, 74 symbols | 12 % |
| CPPEH | 5,444 B, 93 symbols | 5,056 B, 85 symbols | 7 % |

Both stripped files pass all their checks in the QEMU harness. What fills
the rest of the file is the relocations, the symbols they need and the
section headers. So stripping helps a little. A file over 16,383 B would
need a larger load buffer (in PSRAM, for example) or loading the file
section by section from the SD card; neither is done yet.

# 18. Every ARM app an `.ELF`: `main (argc, argv)` and libunix

The goal: an app is a normal program, built like one, and loaded by one
loader (`scl::reloc`). The plan, in four steps:

1. ARM apps become `.ELF`, with `main (argc, argv)` and a small C library
   (this section);
2. a RISC-V relocation applier (`R_RISCV_32`, `CALL_PLT`, `PCREL_HI20`,
   `PCREL_LO12_I`, `PCREL_LO12_S`), as an SCL patch: RISC-V `.ELF` apps,
   native and guest;
3. C++ ARM guests on the RISC-V root (the supervisor export table,
   Section 9);
4. `.BIN` removed.

**Why `scl::reloc`, and not one of SCL's other loaders** (each tried with
the project's compilers):
- `-fPIC -shared` (SCL's shared-library loaders): ARM C++ with exceptions
  does not link (`R_ARM_REL32 against _ZTIi ... can not be used when making
  a shared object`); RISC-V GCC here has no `-shared` or `-pie`, and
  `-static-pie` gives a fixed-address executable with no relocations, on
  both toolchains;
- a linked executable must resolve every import at link time
  (`undefined reference to __cxa_guard_acquire`);
- `scl::static` needs `std::vector` / `std::string` and patches main's GOT.

SCL loads libraries, not programs, as the user noted: the program part
(`main`, `argc` / `argv`, the C library) is added on the app side, by
libunix, so the loader itself stays as it is.

## 18.1 libunix (`tests/rp2350-unix-lite/libunix/`)

- `crt0.c` defines `app_entry (sys, arg)`, the symbol the loader looks
  for. It keeps `sys` in `__unix_sys` and calls `main (argc, argv)` with
  the block `arg` points to.
- `stdio.c` (`printf` and family), `string.c`, `sys.c` (the OS calls, under
  POSIX names where there is one: `getpid`, `usleep`, `sleep`,
  `sched_yield`, `sched_getcpu`, `mmap`, `munmap`, `mprotect`; the others
  as `sys_*`).
- It calls the OS only through the `sys` table, so it **imports nothing**:
  a C app is an `.ELF` with no undefined symbols. That is what lets the
  RISC-V root run it as a guest with no export table: `arm_sup` passes its
  own `sys`.
- `%f` is computed in `float`: double would pull about 4 KB of libgcc
  routines into every app that prints a float. Only `__aeabi_d2f` comes in
  (varargs pass floats as double). A half rounds up (`%.0f` of 2.5 gives
  3; glibc gives 2).
- `libgcc-app-arm.a`: libgcc without its ARM unwinder (`unwind-arm.o`,
  `libunwind.o`, `pr-support.o`, `unwind-c.o`). With the full libgcc, CPPEH
  grew from 7.6 to 17.1 KB with a second unwinder; the OS has one and
  exports it (Section 17).
- Built by `make` in its folder (for the standalone Makefiles) and by
  `cmake/guest-apps.cmake` (for the built-in apps).

## 18.2 `argc` / `argv`

`exec NAME a b c` puts `NAME a b c` into the slot (`proc_slot_t::args`,
`unix_args_t` in `unix_abi.h`: `argc`, `argv[9]`, 128 bytes of strings)
and passes its address as `arg`. At most 8 words and 128 bytes: the rest
is cut, with a warning. `spawn` passes only the name. Old `app_entry`
apps get the address too (they used to get `0x42`); the ones that use
`arg` use it only as a seed for their own test patterns.

## 18.3 The apps

| App | Source | API | File |
|---|---|---|---|
| HELLO, VMEM, SMPAPP, PROD, CONS, QUIET, CASE | `tests/rp2350-unix-lite/apps/*.c` | `main`, libunix | 3.3 to 6.4 KB (`.ELF`, CMake) |
| MAT-ARM | `solver/mat_arm.c` | `main`, libunix | 8.9 KB |
| CALC | `calc/calc.c` | `main`, libunix | 5.8 KB |
| CPPDEMO, CPPEH | `cppdemo/`, `cppeh/` | `main`, libunix, C++ | 6.3 KB, 7.6 KB |
| OPER, TPC, TSND, TRCV | `oper/`, `tpc/`, `tpc-split/` | `main`, libunix, on both ISAs (Section 19) | 4.8 to 7.1 KB |

The loader finds `app_entry` by name in both kinds. Exit codes are as
before.

## 18.4 OS changes (`main.cpp`)

- `proc_spawn (slot, filename, nargs, args)` builds the argument block.
- The loader (`elf_load`) is on both roots; the C++ runtime of native
  apps (heap, `new`, `atexit`, guards, exceptions, the export table) only
  on the ARM root (`ELF_NATIVE_RT`). On the RISC-V root an import is never
  found.
- An ARM `.ELF` on the RISC-V root is a guest: placed by `elf_load`, then
  started on Core 1 like a `.BIN` guest (`code_addr` = the slot image,
  `entry_off` = `app_entry`). A guest with constructors / destructors is
  refused for now; its unwind tables, if any, are dropped when it is
  reaped.
- The loader sets libunix's `__unix_sys` before the constructors run, so
  a C++ global constructor may call `printf`.
- `kill HELLO` matches `HELLO.ELF` as it matched `HELLO.BIN`.
- CMake: SCL is built for both roots (`scl::reloc` on RISC-V; it accepts
  only `EM_ARM` files, whatever the CPU it runs on, and writes with
  `memcpy`, so alignment is no issue on Hazard3).

## 18.5 An SCL bug found on the way

The ARM applier treated `R_ARM_THM_JUMP24` to a Thumb function as an
interworking branch and refused it (`an ARM/Thumb branch that needs a
veneer`); the check was inverted. GCC emits `THM_JUMP24` for tail calls
(`b.w`), which libunix has. Fixed in SCL's `common-elf-reader` submodule
(`(S & ~1) + A - P`), with a unit test; the patch is
`patches/elf32_read_parse-new/0001-...`, applied by
`scripts/clone-deps.sh`. SCL's host tests pass (36/36).

## 18.6 Tested

| What | Where | Result |
|---|---|---|
| `printf` against glibc, 12 cases | PC | equal, except `%.0f` of 2.5 (see above) |
| an app with `argc` / `argv`, `snprintf`, `%f`, globals | QEMU `mps2-an505`, `main.cpp`'s loader | right output, returns 25, slot heap fully free after |
| the same app, loaded as a guest (no `sys` at load, no C++ runtime) | QEMU | same output |
| `OPER.ELF` (old API), native and guest | QEMU | the four results, returns 0 |
| CPPDEMO, CPPEH with `main` | QEMU | 0 failed checks |
| CPPDEMO as a guest | QEMU | refused: constructors |
| ARM root, RISC-V root, `APPS=all` | build | both link; every ARM app `.ELF` with no imports |

**Not run yet: the board.** With Section 19, the self-test has 2 more
checks: ARM `--all` 89; RISC-V `--all` 85 + 4 skipped.

# 19. The RISC-V apps of `rp2350-unix-mixt` as `.ELF` too

Every app of `tests/rp2350-unix-mixt/` is now an `.ELF`, on both ISAs,
built from one source with `main (argc, argv)` and libunix:

| Folder | ARM | RISC-V |
|---|---|---|
| `oper/` | `OPER.ELF` | `OPER-RV.ELF` |
| `tpc/` | `TPC.ELF` | `TPC-RV.ELF` |
| `tpc-split/` | `TSND.ELF`, `TRCV.ELF` | `TSND-RV.ELF`, `TRCV-RV.ELF` |
| `solver/` (built-in, CMake) | `MAT-ARM.ELF` | `MAT-RV.ELF` |
| `calc/`, `cppdemo/`, `cppeh/` | `CALC.ELF`, `CPPDEMO.ELF`, `CPPEH.ELF` | (ARM only: FPU, C++ runtime) |

The seven RISC-V built-ins of `rp2350-unix-lite/apps_rv/` (H-RV, ...) stay
`.BIN`.

## 19.1 The RISC-V applier (SCL)

`include/reloc/riscv-reloc.hpp` (new, header only) and
`apply_relocs_riscv()` in `reloc-loader.cpp`; the patch is
`patches/SCL-shared-new/0003-reloc-RISC-V-RV32-relocatable-objects.patch`.

- `place_module` takes `EM_RISCV` as well as `EM_ARM` and records it in
  `module::machine`; `apply_relocs` then takes `SHT_RELA` (12-byte
  entries, explicit addend) for RISC-V and `SHT_REL` for ARM.
- Types: `32`, `32_PCREL`, `BRANCH`, `JAL`, `RVC_BRANCH`, `RVC_JUMP`,
  `CALL`, `CALL_PLT`, `PCREL_HI20`, `PCREL_LO12_I` / `_S`, `HI20`,
  `LO12_I` / `_S`, `ADD8/16/32`, `SUB6/8/16/32`, `SET6/8/16/32`. Branch
  ranges are checked. `RELAX` and `ALIGN` are ignored: nothing is relaxed,
  so the code stays as the assembler made it.
- A `PCREL_LO12` names the `auipc` (its symbol is the label of the
  `auipc`); its value is that of the `PCREL_HI20` at that site, looked up
  in the same section.
- What Section 10 expected, minus `GOT_HI20` / TLS: apps are not PIC and
  have no thread-locals; an unknown type is logged and refused.
- SCL's host tests still pass (symtab / link context; common-elf-reader
  78/78 and arm-reloc 36/36). `scripts/clone-deps.sh` now applies only the
  patches not yet on the local branch (by subject), so a clone patched
  before gets 0003 alone.

## 19.2 Build

- libunix builds for both ISAs (`libunix/Makefile`: `build-arm/`,
  `build-rv/`; `cmake/guest-apps.cmake`: `libunix-arm/`, `libunix-rv/`).
- RISC-V flags: `-mcmodel=medany -mno-relax -msmall-data-limit=0
  -fno-asynchronous-unwind-tables -fno-unwind-tables`; `app_elf.ld` puts
  `.sdata` / `.sbss` / `.srodata` into `.data` / `.bss` / `.rodata` and
  drops `.eh_frame`. libgcc's soft float comes from the toolchain's
  `-lgcc`.
- The standalone Makefiles include `tests/rp2350-unix-mixt/elf-app.mk`
  (the tools and the flags of both ISAs). CMake builds MAT-RV with
  `app_elf(... RV ...)`.

## 19.3 The size issue, and the 40 KB read area

A RISC-V `.ELF` file is 3 to 4 times its placed size: OPER-RV is 20,976 B
for 7,940 B placed; MAT-RV 29,580 B for 10,856 B. The toolchain's libgcc
was built with relaxation, so every branch in its soft-float routines
carries a `BRANCH` / `RVC_*` / `RELAX` relocation and a local symbol, and
`--strip-unneeded` must keep them. That broke the old 16,383-byte file
limit, so:

- `exec` reads the file into `p->image` + `p->stack0` together (40 KB,
  contiguous in `proc_slot_t`, checked by a `static_assert`), moves it to
  the end, and lets the loader place the sections from the start; it first
  adds up the placed size (`elf_placed_bytes`), which must stay below the
  file. The file is then dead: `stack0` becomes the thread's stack.
- File limit 40,959 B: `exec`, `seed-apps.py` (`--max`, from CMake),
  the shell's `rx` / `tx` and `xfer.py`. `rx` / `tx` first had a static
  40 KB buffer (`s_xfer_buf`, +24 KB of SRAM); on the RISC-V root that
  took the heap from 41 KB to 16.5 KB, too little for µOS++'s 8 KB main
  and idle stacks, and the root no longer booted (no output at all). Now
  they borrow the image + main stack of a free process slot (the area
  `exec` uses), and the static buffer is gone: the RISC-V root's heap is
  57 KB, and both roots use 16 KB less SRAM than before the ELF work.
  `rx` / `tx` refuse only when all 4 slots are busy.

Rebuilding libgcc's soft float without relaxation would make the files
about a third as big; not done (it means a second libgcc build).

## 19.4 Native or guest

`e_machine` against the root: 40 on the ARM root and 243 on the RISC-V root
run natively, the other one as a guest on Core 1. Only a native app on the
ARM root resolves imports (the C++ runtime); every other case uses a
resolver that refuses all imports, so a guest that needs the OS's C++
runtime fails at load with a clear message.

## 19.5 Tested

| What | Where | Result |
|---|---|---|
| `OPER-RV.ELF` native | QEMU riscv32 `virt` (Hazard3-like `-cpu`, no F/D), `main.cpp`'s `elf_load` with `ROOT_RV = 1` | 7, 12, 3.750, 3.375; returns 0 |
| an argument test app (`argc`, `argv`, `%f`) | same | argc 3, right argv, returns 7 |
| `TPC-RV.ELF` (no threads in the harness) | same | 10/10 OK in one thread, returns `0x2a` |
| `MAT-RV.ELF` (29,580 B file) | same | 10 sweeps, `max|x-x_true| = 4.172e-06` PASS |
| `TSND-RV.ELF` alone | same | 0/10 after the timeout, returns -2 (no partner, as meant) |
| `OPER.ELF`, `CPPEH.ELF` native | QEMU `mps2-an505` | right results; 0 failed checks, heap clean |
| `OPER-RV.ELF`, `MAT-RV.ELF` as guests placed on the ARM root | QEMU `mps2-an505` | loaded; the placed image of OPER-RV is byte-equal (hash) to the one the RISC-V harness places and runs |
| both roots, `APPS=all` + the 11 mixt `.ELF` (27 apps) | build | both link; no app has imports |

New self-test group (2 checks, when both files are in the image):
`spawn OPER.ELF OPER-RV.ELF`, then `wait` must succeed (OPER returns -1 on
a wrong result). **Not run yet: the board.**

# 20. No more `.BIN`: every app an `.ELF`

The last step of the plan in Section 14 that touches the format: the seven
RISC-V built-ins of `tests/rp2350-unix-lite/apps_rv/` (H-RV, VMEM-RV,
SMP-RV, PROD-RV, CONS-RV, QUIET-RV, CASE-RV) are now `.ELF` apps with
`main (argc, argv)` and libunix, and the flat-binary path is removed.

## 20.1 The apps

Each `*_rv.c` was rewritten with libunix and keeps its output text, log
file (`HELLORV.LOG`, `XXX.TXT`) and exit code (`0x900`, `0x700`, `0xC00`,
`0xD00`, `0xB00`, `0xA00`, `0xE00` + ASID), so the self-test and the board
scripts see the same thing. Where the old code used `arg` as a pattern
seed, the new one uses the ASID (or PID), as the ARM conversions did
(`arg` is now the address of the argument block). CMake builds them with
`app_elf()`, like every other app.

| App | `.BIN` before | `.ELF` file | placed |
|---|---|---|---|
| H-RV | 556 B | 22,448 B | 8,136 B |
| VMEM-RV | 584 B | 22,364 B | 8,152 B |
| SMP-RV | 832 B | 22,820 B | 8,364 B |
| PROD-RV, CONS-RV | 596 B, 584 B | 22,340 B, 22,420 B | 8,156 B, 8,136 B |
| CASE-RV | 280 B | 22,176 B | 8,000 B |
| QUIET-RV (no `printf`) | 244 B | 3,592 B | 824 B |

The growth is libunix's `printf`: its `%f` is computed in `float`, which on
Hazard3 is libgcc's soft float, so every RISC-V app that prints carries
those routines (about 7 KB placed, the rest of the file is relocations and
symbols; Section 19.3). It fits the slot easily (8 KB of 24 KB). A
`printf` without `%f` for apps that do not need it would make them much
smaller (not measured; QUIET-RV, which does not print, places 824 B); not
done.

## 20.2 What was removed

- `exec`'s flat-binary branch, `upic_header_t`, `UPIC_MAGIC` /
  `URV3_MAGIC`, `NATIVE_MAGIC` / `GUEST_MAGIC`: a file that is not an ELF
  object is refused (`is not an .ELF app`).
- The `ELF_APPS` switch: the loader is always there.
- `apps/app.ld`, `apps_rv/app_rv.ld`, the `-fPIC` app flags;
  `guest_bin()` became `sup_bin()`, which builds only the two guest
  supervisors (raw binaries the root copies to Core 1's address; not apps).
- `kill NAME` matches `NAME.ELF` only.

## 20.3 Tested

| What | Where | Result |
|---|---|---|
| H-RV, QUIET-RV, CASE-RV, VMEM-RV, PROD-RV, CONS-RV | QEMU riscv32 `virt`, `main.cpp`'s loader | same output as before; exit `0x903`, `0x703`, `0xC03` (`Hello_RP2350!` -> `hELLO_rp2350!`), `0xD03`, `0xB03`, `0xA03` |
| SMP-RV | same | runs; reports `FA` only because the harness's `mmap` ignores the fixed address `0x60000000` the app writes to (as the ARM SMPAPP, which passes on the board) |
| both roots, `APPS=all` | build | all 16 built-ins `.ELF`, no imports |

**Not run yet: the board.** The self-test counts do not change.

# 21. C++ apps as ARM guests on the RISC-V root

Until now a C++ `.ELF` app ran only natively on the ARM root: its imports
(`new`, `__cxa_throw`, ...) were linked against the C++ runtime inside the
ARM kernel. On the RISC-V root an ARM app runs as a guest on Core 1, under
`arm_sup`, and could not import anything; CPPDEMO and CPPEH were skipped
(4 checks).

## 21.1 Where the runtime lives

On Core 1, in `arm_sup`. The other choice, sending each call to the RISC-V
OS on Core 0, was rejected:

- every `new` / `delete` would become a round trip between the cores, not a
  function call;
- the exception unwinder cannot run on Core 0 at all: it walks the ARM
  app's registers and stack, and Core 0 is a RISC-V core.

The scheduler cannot "choose" either: an ARM app can run only on Core 1
switched to ARM, and µOS++ (RISC-V code) does not run there meanwhile.

## 21.2 What `arm_sup` gives (`arm_sup/arm_rt.c`)

The same runtime as the ARM root's (Section 7 of this document):

| Part | How |
|---|---|
| `malloc`, `free`, `calloc`, `realloc`, `new`, `delete` | first-fit heap on the rest of the app's slot image (`[heap_lo, heap_hi)` from Core 0) |
| global constructors / destructors | `arm_task_run`: `.init_array`, then `app_entry`, then the `atexit` list and `.fini_array` in reverse |
| `atexit`, `__aeabi_atexit`, `__cxa_atexit` | 16 entries per task |
| `__cxa_guard_*` | no lock: Core 1 switches tasks only when a task yields |
| `__cxa_pure_virtual`, out of memory in `new` | the task ends with `-1` and `[ARM guest] fatal: ...` |
| exceptions and RTTI | the full libsupc++ and libgcc's ARM EHABI unwinder, linked into `arm_sup` |
| per-task exception state | `__cxa_get_globals(_fast)` returns the running task's 3 words |
| exception objects | `__cxa_allocate_exception` on the slot heap |
| uncaught exception | the terminate handler (and `__gnu_cxx::__verbose_terminate_handler`, which would pull in stdio and the demangler, 48 KB) end the task |
| unwind tables | `__gnu_Unwind_Find_exidx`: the app's sorted `.ARM.exidx` for a PC in its image, else `arm_sup`'s own (`__cxa_throw` and friends) |

## 21.3 How a guest is linked

- One list of names, `tests/rp2350-unix-mixt/shared/arm_sup_exports.h`
  (an X-macro), used twice:
  - `arm_sup/arm_exports.c` builds the table: the number of entries, then
    the addresses in that order. Word 7 of `arm_sup`'s vector table points
    at it; word 8 is `&g_arm_api`.
  - Core 0 (`main.cpp`, `arm_sup_resolve`) has the names. It reads the
    addresses from the `arm_sup` image in its own flash
    (`g_seed_arm_sup_bin`), so linking needs no running Core 1.
- Core 0 writes word 8 into the app's `__unix_sys`, so a constructor can
  already call `printf`.
- Core 0 fills the task slot of the mailbox with the heap bounds,
  `.init_array` / `.fini_array`, and the app's sorted unwind table. SCL's
  loader builds that table and records it in its registry on Core 0; Core 0
  reads it back with `__gnu_Unwind_Find_exidx (image base)`.
- `rv_task_slot_t` gained these 8 words in both `rv_bridge.h` and
  `guest_bridge.h` (they describe the same mailbox): 64 bytes, checked by a
  `static_assert`. `rv_sup` ignores them.

## 21.4 Memory

| | Before | Now |
|---|---|---|
| `arm_sup.bin` | 4,044 B | 18,256 B (built with `-ffunction-sections -Wl,--gc-sections`) |
| `arm_sup` area | 12 KB at `0x2007C000` | 20 KB at `0x2007A000` |
| RISC-V root RAM (`unix_rv.ld`) | 496 KB | 488 KB |
| RISC-V root µOS++ heap | 57 KB | 48 KB |

The heap must stay well above what µOS++ allocates before `main` (the
8 KB main and idle stacks): at 16.5 KB the RISC-V root did not boot at all
(no output), see the `rx`/`tx` change in Section 20.

## 21.5 Tested

| What | Where | Result |
|---|---|---|
| CPPDEMO linked against `arm_sup`'s export table, run by `arm_task_run` | QEMU `mps2-an505`, `arm_rt.c` unchanged | 0 failed checks, both global destructors, slot heap fully free |
| CPPEH, same way | same | 0 failed checks: throw/catch, 6-frame unwind with destructors, rethrow, `catch (...)`, exception in a constructor under `new`, `dynamic_cast`, `typeid` |
| an app that throws and never catches | same | `[ARM guest] fatal: uncaught C++ exception (std::terminate)`, the task ends with `-1` |
| both roots, `--all` | build | both link; `arm_sup` fits its 20 KB |

**Not run yet: the board.** The RISC-V root's self-test with `--all` should
now be 89, with nothing skipped.
