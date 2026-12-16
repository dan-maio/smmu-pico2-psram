---
title: "C and C++ apps as ELF objects: the loader and the C++ runtime (design)"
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

**State (16 December 2026):**

| | ARM root | RISC-V root |
|---|---|---|
| ARM C apps | native | guests on Core 1 (`arm_sup`) |
| RISC-V C apps | guests on Core 1 (`rv_sup`) | native |
| ARM C++ apps (globals, `new`, exceptions, RTTI) | native, runtime in the OS | guests, runtime in `arm_sup` |
| RISC-V C++ apps | only C++ that needs no runtime (templates, classes, virtual functions) | same |
| Board | `--all`: boot self-test 89 pass / 0 fail; `mux.py` 19/0; `test-shell.py` 26/0 | `mux.py` and `test-shell.py` pass; the boot self-test with the C++ guests: see Section 13 |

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
2. **The app's data lives in its SRAM slot**, next to its code.
3. **The C++ runtime is in the system, once:** `operator new` / `delete`,
   the `__cxa_*` functions and the unwinder. Apps import them by name; they
   do not carry them.
4. **One file runs on both roots:** natively on the root of its ISA, as a
   guest on Core 1 of the other.

# 3. The picture

```text
 PC (no extra tool)                 board, at exec MYAPP.ELF a b
 ------------------                 --------------------------------------------------
 gcc/g++ ... -r -T app_elf.ld       proc_spawn() (shell thread, Core 0 or 1):
   + libunix (crt0, printf, ...)      1. read the file into the slot's image area and
   = MYAPP.ELF (ET_REL: sections,        main stack (40 KB together), move it to the end
     symbols, relocations)            2. e_machine: native or guest
        |                             3. check what will be placed fits below the file
        |  copy to the SD card        4. scl::reloc: place the SHF_ALLOC sections from
        +------------------------>       the start, zero .bss, resolve the imports by
                                         name, apply the relocations, sort and record
                                         the .ARM.exidx table
                                      5. record app_entry, .init_array, .fini_array,
                                         the heap (the rest of the 24 KB); set
                                         libunix's __unix_sys; build argc / argv
                                    native: the process's µOS++ thread
                                      6. constructors, app_entry -> main, destructors
                                    guest: Core 1 switches ISA; the supervisor
                                      6. (arm_sup) constructors, app_entry, destructors
```

The ELF object *is* the format: it already holds the section sizes, the
symbol names and the relocations. The file itself is not kept: once
placed, its bytes in the main stack become the thread's stack.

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
| loads an `ET_REL` object into a RAM arena the caller gives | the arena is the slot's image area |
| copies only the `SHF_ALLOC` sections; `.bss` is zeroed, not stored | data goes into the slot |
| resolves undefined symbols through a resolver the caller gives | the OS's (or `arm_sup`'s) export table |
| applies the relocations; no GOT, no PLT | the app's code is plain code after loading |
| sorts the `.ARM.exidx` sections into one table and registers it (`dl_exidx_register`) | exceptions |
| keeps no global state of its own; calls `scl_loader_lock` / `unlock` (recursive) | 4 slots, 2 cores |

The patches:

| Patch | What |
|---|---|
| `SCL-shared-new/0001` | `reloc::load_no_init()` (load without running the constructors) and `reloc::section_ranges()` (where `.init_array` / `.fini_array` are) |
| `SCL-shared-new/0002` | `module::used` is the real end of what the loader put in the arena: alignment padding and the sorted `.ARM.exidx` table included (the heap began on top of that table before) |
| `SCL-shared-new/0003` | RISC-V (RV32) relocatable objects: `EM_RISCV`, `SHT_RELA`, the RISC-V applier (`include/reloc/riscv-reloc.hpp`; Section 10) |
| `SCL-shared-new/0004` | `reloc::load_split_no_init()`: the code (sections that are not writable, the sorted `.ARM.exidx`) to one area and the globals to another, each with a buffer and a run address (the address the code is linked for may differ from where it is written: for flash later). `module::code_run`, `data_run`, `data_used`, `exidx_base`, `exidx_count` |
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
| file | `MYAPP.ELF` (8.3 name) | `MYAPP-RV.ELF` |

- **`-mlong-calls`** (ARM): a call to an imported function goes through a
  literal word (`R_ARM_ABS32`), so it reaches any address.
- **`-mno-relax`** (RISC-V): the loader does not shrink code like a linker.
- **The 48-section limit.** SCL keeps at most 48 sections per module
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
  standalone Makefiles) and by CMake (`apps/libunix-arm/`, `libunix-rv/`).

## 5.2 `argc` / `argv`

`exec NAME a b c` puts `NAME a b c` into the slot (`proc_slot_t::args`, a
`unix_args_t` of `unix_abi.h`: `argc`, `argv[9]`, 128 bytes of strings) and
passes its address as `arg`. At most 8 words and 128 bytes: the rest is
cut, with a warning. `spawn` passes only the name.

## 5.3 Sizes (measured)

| App | File | Placed |
|---|---|---|
| `OPER.ELF` / `OPER-RV.ELF` | 4,808 / 20,976 B | 3,068 / 7,940 B |
| `TPC.ELF` / `TPC-RV.ELF` | 6,728 / 23,888 B | 3,312 / 8,888 B |
| `MAT-ARM.ELF` / `MAT-RV.ELF` | 8,900 / 29,580 B | 5,440 / 10,856 B |
| `CPPDEMO.ELF` | 6,268 B | 3,000 B |
| `CPPEH.ELF` | 7,608 B | 3,592 B |
| `QUIET-RV.ELF` (no `printf`) | 3,592 B | 824 B |

A RISC-V file is 3 to 4 times its placed size: the toolchain's libgcc was
built with relaxation, so every branch in its soft-float routines carries a
relocation and a local symbol, which stripping must keep. Every RISC-V app
that prints carries libgcc's soft float (about 7 KB placed) for `printf`'s
`%f`.

# 6. Loading, step by step (`proc_spawn`, `elf_load`)

1. **Read** the file: with PSRAM, into the largest free gap of the PSRAM
   app area (512 KB at `0x11080000`, a table of up to 16 used blocks, first
   fit), reserved while the app loads. Without PSRAM, into the slot's image
   area and main stack together (`p->image` + `p->stack0`, 24 + 16 KB,
   contiguous, checked by a `static_assert`); the thread has not started,
   so this costs no memory, and the file limit is 40,959 B. The seed
   (`seed-apps.py --max`), `rx` / `tx` and `xfer.py` keep 40,959 B. Anything not starting with `\x7fELF` is refused (`is not an
   .ELF app`).
2. **Native or guest:** `e_machine` 40 (ARM) or 243 (RISC-V). Of the root's
   ISA the app runs natively, else as a guest on Core 1. Any other value is
   refused.
3. **Make room:** the file is moved to the end of the area (4-byte
   aligned). With PSRAM, `elf_split_bytes` gives the code (sections that
   are not writable, plus the sorted `.ARM.exidx`), which must stay below
   the file, and the globals, which must fit in 24 KB. Without PSRAM,
   `elf_placed_bytes` adds up everything; it must stay below the file and
   within 24 KB.
4. **Load:** `reloc::load_split_no_init()` places the code from the start
   of the gap and the globals from the start of the image area (without
   PSRAM, `reloc::load_no_init()` places everything in the image area),
   zeroes `.bss`, resolves the imports and applies the
   relocations (ARM `SHT_REL` or RISC-V `SHT_RELA`: either root loads either
   kind, it is data work). The resolver (Section 7):
   - native ARM app on the ARM root: the OS's export table;
   - ARM guest on the RISC-V root: `arm_sup`'s export table;
   - any RISC-V app: none, every import is refused.
5. **Record**, while the file is still there (`reloc::sym` reads its
   symbol table): `app_entry`, the `.init_array` / `.fini_array` ranges,
   the heap (from the end of what was placed in the image area to the end
   of the 24 KB), `p->code_base` (where the code runs) and `p->code_blk`
   (its app-area block: the gap shrinks to the code; it is freed, and the
   unwind table unregistered, when the slot is reaped).
   libunix's `__unix_sys` is set now (the OS's table, or `arm_sup`'s for an
   ARM guest), so a constructor may already call `printf`.
6. **Run:**
   - native: the process thread (`proc_trampoline`) runs the constructors,
     `app_entry`, then the destructors (the `atexit` list, then
     `.fini_array`, both in reverse);
   - ARM guest: Core 0 fills the task slot of the mailbox (code, entry,
     argument block, stack, heap, `.init_array` / `.fini_array`, the unwind
     table) and Core 1's `arm_sup` does the same in `arm_task_run`;
   - RISC-V guest on the ARM root: `rv_sup` runs `app_entry`; a RISC-V
     guest with constructors or destructors is refused at load.
7. **End:** the slot is reused whole, so a leak in an app cannot leak the
   system. The unwind table is unregistered when the slot is reaped.

# 7. The C++ runtime and what is exported

## 7.1 The parts

| Part | How |
|---|---|
| `malloc`, `free`, `calloc`, `realloc`, `new`, `delete` (all forms) | a first-fit heap per slot: blocks of `[8-byte header | payload]`, free neighbours merge while searching |
| `operator new` out of memory | the app thread ends with `-1` (`fatal: out of memory in operator new`); the `nothrow` forms return null |
| global constructors / destructors | `.init_array` before `app_entry`; `__aeabi_atexit`, `__cxa_atexit`, `atexit` (16 entries) and `.fini_array` after, in reverse |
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

## 7.2 Two copies: the ARM root's OS, and `arm_sup`

The runtime is ARM code, so it can serve only ARM apps, and it must run on
the core that runs the app.

| | ARM root (native ARM apps) | RISC-V root (ARM guests on Core 1) |
|---|---|---|
| where | `main.cpp`, `ELF_NATIVE_RT` | `tests/rp2350-unix-mixt/arm_sup/arm_rt.c` |
| export table | `g_app_exports[]` + `APP_RT_SYMBOLS` (97 names) | `shared/arm_sup_exports.h` (the same 97 names), table built by `arm_exports.c` |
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

# 8. The slot: code, data, heap and stacks

With PSRAM (the usual case), the code is not in the slot:

```text
 PSRAM app area (512 KB, 0x11080000)       p->image (24 KB)              p->stack0  p->stack1
 | code: .text .rodata .init/.fini_array |  | .data .bss | heap ->     |  | main   |  | 2nd  |
 |   sorted exidx  (one block per app)   |  |<-globals->|<--- rest --->|
 the file is read into the largest free gap at exec, then the gap shrinks to the code
```

Without PSRAM, everything is in the slot:

```text
 p->image (24 KB, app_image_kb)                               p->stack0 (16 KB)  p->stack1 (4 KB)
 | .text .rodata .data .bss .init/.fini_array  sorted exidx | heap -> |  main thread   |  2nd thread  |
 |<---------------- placed by the loader ------------------>|<- rest->|
 |<------------ the file is read here at exec (40 KB), then dropped ---------------->|
```

- `s_procs` is 191,616 B: 4 slots of 47,904 B (image 24 KB, `stack0`
  16 KB, `stack1` 4 KB, bookkeeping) *(measured)*.
- The heap is the rest of the image area. `operator new` finds the process
  from the calling thread (`current_proc()`, native) or the running task
  (`g_cur_slot`, `arm_sup`).
- Big data belongs in virtual memory (`mmap`, `sys_vmalloc`), not in the
  slot heap.
- The sizes are in `os_config.json`: `app_image_kb` (24), `default_stack_kb`
  (16), `thread_stack_kb` (4), `max_procs` (4) (README §6.6).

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
  `shared/guest_bridge.h`, which describe the same mailbox; 64 bytes,
  checked by a `static_assert`): code address, entry offset, argument,
  stack top, the command / state / exit / stop words, and for C++ guests
  the heap bounds, `.init_array` / `.fini_array` and the unwind table.
  SCL's loader builds the sorted `.ARM.exidx` table and registers it on
  Core 0; Core 0 reads it back with `__gnu_Unwind_Find_exidx (image base)`
  and puts it in the task slot. `rv_sup` ignores these fields.
- **`arm_task_run`** (Core 1, on the task's stack): clears the task's
  exception state and atexit list, sets up the heap, runs `.init_array`,
  calls `app_entry`, runs the atexit list and `.fini_array`, and ends the
  task with the exit code.
- **RISC-V guests** (`rv_sup`, on the ARM root) have no runtime: no
  imports, and constructors / destructors are refused.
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
- **The unwinder's table list** (SCL's registry, at most 8 entries, enough
  for 4 slots) is shared by both cores and changed under the loader lock.
- **No lazy binding:** everything is bound at load.

# 12. Memory (measured)

| | ARM root | RISC-V root |
|---|---|---|
| RAM in the linker script | 504 KB (top 8 KB: `rv_sup`, mailbox, its stack) | 488 KB (top 24 KB: `arm_sup` 20 KB, mailbox, its stack) |
| guest supervisor | `rv_sup.bin`, 2,884 B | `arm_sup.bin`, 18,256 B: the supervisor and the C++ runtime of ARM guests (libsupc++, the unwinder; built with `-ffunction-sections -Wl,--gc-sections`) |
| C++ runtime in the kernel | the full libsupc++ and the unwinder, about 14 KB of flash | none |
| what is left | 67,688 B free above the stack (the µOS++ heap is a fixed 16 KB) | the µOS++ heap: 49,296 B |

The RISC-V root's µOS++ heap is what is left between its `.bss` and
`arm_sup`. µOS++ allocates the 8 KB main and idle stacks from it before
`main`: below about 17 KB the root does not boot at all (no output). So a
new static SRAM buffer on that root must be weighed against this heap; the
shell's `rx` / `tx` have no buffer of their own for that reason, they
borrow a free slot's 40 KB.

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
| boot self-test, `--all` (27 apps) | 89 pass / 0 fail | expected 89 pass / 0 fail, with CPPDEMO and CPPEH as guests (to be read on the UART) |
| `mux.py --test` | 19 / 0 | 19 / 0 |
| `test-shell.py` | 26 / 0 | 26 / 0 |

The self-test's C++ group (2 checks per app): `exec CPPDEMO.ELF` /
`CPPEH.ELF`, then `wait`; the app returns the number of its failed checks,
so exit 0 is a pass.

# 14. What C++ allows

| Feature | ARM apps (both roots) | RISC-V apps |
|---|---|---|
| templates, classes, virtual functions | yes | yes |
| global variables (`.data`, `.bss`) | yes | yes |
| global objects with constructors / destructors | yes | no (no runtime: an `atexit` import is refused) |
| `new` / `delete`, `malloc` / `free` | yes, on the slot heap | no |
| function-local statics (guarded) | yes | only with `-fno-threadsafe-statics` and no destructor |
| exceptions, RTTI | yes (`-fexceptions -frtti`) | no |
| `thread_local` | no | no |
| standard library | header-only parts, and what the export list has | header-only parts |

No `iostream`, `std::string` or containers that allocate through the
library: they need parts of libstdc++ that are not exported.

# 15. Decisions

| Question | Decision |
|---|---|
| file format | the compiler's relocatable object, `.ELF`, 8.3 names (`NAME.ELF`, `NAME-RV.ELF`) |
| loader | SCL's `scl::reloc`, cloned and patched by `scripts/clone-deps.sh` |
| program support | on the app side, libunix (`crt0`: `main (argc, argv)`) |
| slot image | 24 KB, `app_image_kb` in `os_config.json`: globals and heap (and the code without PSRAM) |
| app code | the PSRAM app area, 512 KB at `0x11080000` (in the slot without PSRAM) |
| file limit | the largest free gap of the app area; without PSRAM 40,959 B (the image area and the main stack together); seeded and pushed files 40,959 B |
| libgcc soft float for RISC-V | in the app (`-lgcc` with `-r`), so one `.ELF` runs on both roots |
| C++ runtime for ARM guests | in `arm_sup` on Core 1, with the same names as the ARM root's OS |
| guest `new` / `delete` | in the supervisor, on the slot heap; nothing goes to Core 0 |

# 16. Not done

- **A C++ runtime for RISC-V apps** (natively on the RISC-V root, and in
  `rv_sup` for RISC-V guests): RISC-V C++ would need its own unwinder
  (DWARF `.eh_frame`) and a much larger `rv_sup` area.
- **Smaller RISC-V files:** libgcc's soft float built without relaxation
  (about a third of the file), or a `printf` without `%f` for apps that do
  not need it.
- Section 9 of `elf_combinations.md` lists every limit with its cause and
  how it could be lifted.
