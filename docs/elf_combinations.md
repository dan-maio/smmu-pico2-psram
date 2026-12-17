# .ELF apps: the four ARM / RISC-V combinations

This page explains, in plain words, what is special about an `.ELF` app in
each of the four cases: an app of one ISA (ARM or RISC-V) on a root of
the same or the other ISA. It describes the current tree (branch
`micro-os-tlb-smmu-elf-opt`). For a step-by-step guide to writing an app, see
`new_app.md`. For the C++ design, see `cpp_apps_design.md`.

## 1. The words used here

- **Root.** The OS image the board boots: either the **ARM root** (both
  cores are Cortex-M33) or the **RISC-V root** (both cores are Hazard3).
  One source, `tests/rp2350-unix-lite/main.cpp`, builds both.
- **Native app.** An app of the root's ISA. µOS++ runs it as normal
  threads on either core.
- **Guest app.** An app of the other ISA. The RP2350 picks each core's
  ISA when the core starts. Core 0 always keeps the root's ISA. So a guest
  can only run on Core 1, after the OS switches Core 1 to the other ISA.
  A small **guest supervisor** then runs on Core 1:
  - `rv_sup` for RISC-V guests on the ARM root;
  - `arm_sup` for ARM guests on the RISC-V root.
- **Slot.** One of the 4 process slots. Each slot has a 24 KB `image` area
  (`app_image_kb`, `os_config.json`) and a 16 KB `stack0` area that follows it directly.

## 2. The four combinations at a glance

| | ARM app | RISC-V app |
|---|---|---|
| **ARM root** | native | guest on Core 1, under `rv_sup` |
| **RISC-V root** | guest on Core 1, under `arm_sup` | native |

The file name says nothing to the OS. The OS reads the ELF header's
`e_machine` field:

- 40 (`EM_ARM`) means an ARM app;
- 243 (`EM_RISCV`) means a RISC-V app.

If it matches the root's ISA, the app is native; otherwise it is a guest
(`main.cpp`: `is_guest_app = (machine == 243) != ROOT_RV`).

By convention, the ARM build of an app is `name-arm.elf` and the RISC-V
build is `name-riscv.elf`. Both come from the same source. An app that uses
libraries lists them before the ISA: `name-lib1-lib2-arm.elf`
(`libraries.md`).

## 3. What is the same in all four cases

### 3.1 The file

- An app is an **ELF relocatable object** (`ET_REL`): a partial link
  (`-r`), not an executable. Anything else is refused, with the message
  "is not an .ELF app".
- An ELF file for another machine is refused too, with "for neither ARM
  nor RISC-V".
- The linker script `apps/app_elf.ld` merges the many small sections of
  C/C++ into a few. The loader takes at most **48 sections**
  (`MAX_SECTIONS`).
- `app_entry` is the entry point. It comes from libunix's `crt0.c`, which
  calls `main (argc, argv)`. The OS refuses a file with no `app_entry`
  symbol.

### 3.2 Loading (always on Core 0)

The loader is SCL's `scl::reloc` (`reloc::load_no_init`), running on
Core 0. Core 0 loads guests too, before Core 1 runs them. The steps
(`exec` in `main.cpp`):

With PSRAM (`reloc::load_split_no_init`):

1. Read the file into the largest free gap of the PSRAM app area (512 KB
   at `0x11080000`), reserved while the app loads.
2. Move the file to the end of the gap.
3. Check, with `elf_split_bytes`, that the code (the sections that are not
   writable, and the merged unwind table) stays below the file and the
   globals (the writable sections) fit in the 24 KB `image`.
4. Place the code from the start of the gap and the globals from the start
   of `image`, and apply the relocations.
5. The file is then dead: the gap shrinks to the code. The block is freed
   when the process is reaped.

Without PSRAM (`reloc::load_no_init`):

1. Read the file into the slot's `image` + `stack0` area (40 KB in a row).
   The file must be **smaller than 40,960 bytes**, so at most 40,959.
2. Move the file to the end of that area.
3. Check, with `elf_placed_bytes`, that what the loader will place from the
   start stays below the file and within the 24 KB `image`. Otherwise the
   OS says how many bytes it needs.
4. Place the sections from the start of `image` and apply the
   relocations.
5. The file is then dead: `stack0` becomes the app's stack.

### 3.3 Relocations: they depend on the app's ISA, not on the root

| | ARM app | RISC-V app |
|---|---|---|
| Relocation sections | `SHT_REL` (addend stored in the code) | `SHT_RELA` (explicit addend) |
| Notes | Thumb branches handled as Thumb; a branch out of range is an error, so apps are built with `-mlong-calls` | each `PCREL_LO12_I/_S` is matched with the `PCREL_HI20` at the address it names; `R_RISCV_RELAX` and `R_RISCV_ALIGN` are ignored (no relaxation: apps are built with `-mno-relax`) |
| Unwind table | the loader merges all `.ARM.exidx` sections into one sorted table at the end of the placed image and registers it (for an ARM guest, Core 0 also passes that table to Core 1) | none (`.eh_frame` is dropped by `app_elf.ld`) |

The RISC-V applier is `include/reloc/riscv-reloc.hpp` (SCL patch 0003).
Besides the PC-relative pairs, it handles the absolute `HI20/LO12`
relocations, `BRANCH`, `JAL`, `CALL`, the compressed branches and jumps,
and the `ADD/SUB/SET` arithmetic relocations.

### 3.4 Calling the OS

- The OS passes a `unix_api_t` table to `app_entry (sys, arg)`. `crt0`
  stores it in `__unix_sys`. libunix's calls (`printf`, `mmap`,
  `sys_thread_create`, ...) all go through it.
- `arg` points to the command line (`unix_args_t`) in the slot, for
  `main (argc, argv)`.
- **Native app:** the table is the root's own. A call is a plain function
  call.
- **Guest app:** the table belongs to the supervisor on Core 1. Most calls
  become a request in the **mailbox at `0x2007F000`**, served by Core 0.
  The mailbox handles one request at a time.

### 3.5 Virtual memory (the `0x60000000`–`0x6FFFFFFF` window)

In all four cases the hardware blocks this window, every access traps, and
the trap handler emulates the instruction. The data is the same memory,
ASID and swap whichever core does it.

| | How the access is trapped | Who serves it |
|---|---|---|
| Native ARM (ARM root) | MPU region, on whichever core runs the app | `libtlb_smmu` (Arm) on that core |
| Native RISC-V (RISC-V root) | locked PMP region | `libtlb_smmu` (RISC-V) on that core |
| RISC-V guest (ARM root) | locked PMP window set by `rv_sup`; it emulates RV32I/C/A loads, stores, LR/SC and AMOs | sent through the mailbox to Core 0 |
| ARM guest (RISC-V root) | two MPU regions set by `arm_sup`; it emulates Thumb-16, Thumb-32, VFP and LDREX/STREX accesses | sent through the mailbox to Core 0 |

For guests, every trapped access is a round trip between the cores, so it
is slower. `sys_vread` / `sys_vwrite` (one call per block) help most there.

### 3.6 Size limits

- With PSRAM: the file fits in the largest free gap of the app area (up to
  512 KB, less the code of the running apps); the globals (data, bss) fit
  in the 24 KB `image`, whose rest is the heap (ARM root and ARM guests).
- Without PSRAM: the file is at most 40,959 bytes, and what the loader
  places (code, data, bss, the merged unwind table) must fit in the 24 KB
  `image`. On the ARM root and for ARM guests, the rest of `image` is the
  app's heap.
- Built-in and pushed apps keep the 40,959 B limit (they must load without
  PSRAM too; `rx` / `tx` borrow a slot's 40 KB).
- The stack is `stack0`, 16 KB.

## 4. Each combination in detail

### 4.1 ARM app on the ARM root (native)

- **Runs on:** either core, as µOS++ threads.
- **Threads:** `thread_create` gives one extra thread, so at most 2 per
  app. They can run on both cores at once.
- **Floating point:** the hardware FPU (`-mfloat-abi=hard`,
  `fpv5-sp-d16`).
- **Imports:** the only combination with a full C++ runtime in the OS. An
  app may import, by name, from the OS export table (`g_app_exports` in
  `main.cpp`):
  - `new`/`delete` and `malloc`/`free`, on the slot heap;
  - `atexit`, `__aeabi_atexit` and `__cxa_atexit`;
  - `__cxa_guard_*`;
  - the memory helpers;
  - exceptions and RTTI: the OS links libsupc++ and the ARM EHABI unwinder
    once.

  An unknown import is refused at load.
- **Constructors and destructors:** run in the app's own thread, before
  and after `app_entry`. Destructors run in reverse order: the atexit list
  first, then `.fini_array`.
- **Exceptions:** state per app thread. An uncaught exception ends the
  app, not the OS.
- **Examples:** `cppdemo-arm.elf` (globals, `new`/`delete`, virtual calls) and
  `cppeh-arm.elf` (exceptions, RTTI).

### 4.2 RISC-V app on the RISC-V root (native)

- **Runs on:** either core, as µOS++ threads, like 4.1. It also gets 2
  threads (for example `smp-riscv.elf`).
- **Floating point:** Hazard3 has no FPU. Floats are done in software by
  libgcc, linked into each app. That is about 7 KB per app when `printf`
  with `%f` is used, so RISC-V apps are bigger: 20–30 KB against 5–9 KB
  for ARM.
- **Imports:** **none**. On this root the OS has no C++ runtime for its
  native apps (`ELF_NATIVE_RT` is only on the ARM root). An app with an
  undefined symbol is refused.
  - So a RISC-V C++ app can't use `new`, exceptions or RTTI.
  - It is built with `-fno-exceptions -fno-rtti -fno-threadsafe-statics
    -fno-use-cxa-atexit` (`elf-app.mk`, `CXX_FLAGS`).
  - Templates, classes and plain code work (`oper-riscv.elf`).
- **Constructors:** `.init_array` / `.fini_array` entries run as in 4.1
  (`elf_run_init` / `elf_run_fini` exist on both roots). But with no
  imports, a global with a destructor (which needs `atexit`) can't link.
- **Heap:** no slot heap. Use `sys_vmalloc` (virtual memory) or static
  buffers.

### 4.3 RISC-V app on the ARM root (guest, Core 1, `rv_sup`)

- **Runs on:** Core 1 only, switched to Hazard3.
  - The switch happens when the first guest starts; Core 1 returns to
    µOS++ when the last guest ends.
  - While guests run, the native apps run on Core 0 only.
- **Scheduling:** `rv_sup`'s cooperative round-robin, up to 4 guests. A
  guest gives up Core 1 only when it calls `yield`, `sleep` or a blocking
  read. Long loops must sleep or yield.
- **Threads:** none: `thread_create` returns -1.
- **Floating point:** software (libgcc), as in 4.2.
- **Imports:** none from the OS (`rv_sup` has no exports); its libraries'
  symbols (`*-riscv.lib`, `libraries.md`).
- **Constructors/destructors:** run by `rv_sup` on Core 1, its libraries'
  first (C constructors: `rv_sup` has no C++ runtime).
- **OS calls:** `rv_sup`'s table, through the mailbox. `__unix_sys` is set
  by `crt0` from `app_entry`'s argument (the OS doesn't set it at load for
  guests on this root).

### 4.4 ARM app on the RISC-V root (guest, Core 1, `arm_sup`)

- **Runs on:** Core 1 only, switched to Cortex-M33. Same switching rules
  as 4.3.
- **Scheduling:** `arm_sup`'s cooperative round-robin, up to 4 guests.
- **Threads:** none: `thread_create` returns -1. This is why `smp-arm.elf`
  (two threads) stops at once with exit -2 on this root, and why the board
  tests use `smp-riscv.elf` there.
- **Floating point:** the hardware FPU. `arm_sup` enables it and saves the
  FP registers when it switches tasks.
- **OS calls:** `arm_sup`'s `g_arm_api` table, through the mailbox.
- **C++ runtime: in `arm_sup` (new; tested in QEMU, not yet on the
  board).** ARM guests now get the same C++ runtime as native ARM apps,
  but it runs on Core 1, inside `arm_sup` (`arm_sup/arm_rt.c`). A call is
  a plain function call on the same core, not a round trip to Core 0.
  - **Allocation:** `new` / `delete` and `malloc` / `free` on the slot
    heap (the rest of the 24 KB image).
  - **Global objects:** `atexit` / `__aeabi_atexit` / `__cxa_atexit`, and
    `__cxa_guard_*` for function-local statics. The guards need no lock,
    because Core 1 runs one guest at a time.
  - **Constructors and destructors:** `arm_task_run` runs `.init_array`,
    then `app_entry`, then the atexit list and `.fini_array`.
  - **Exceptions and RTTI:** the full libsupc++ and libgcc's ARM EHABI
    unwinder are linked into `arm_sup`. The unwinder has to run on Core 1,
    because it walks the ARM app's own registers and stack.
    - Each task has its own exception state (`__cxa_get_globals`).
    - Exception objects go on the slot heap.
    - An uncaught exception, or `std::terminate`, ends only that task, as
      if it returned -1. It prints `[ARM guest] fatal: ...`.
    - `__gnu_Unwind_Find_exidx` in `arm_sup` returns the app's sorted
      `.ARM.exidx` table. Core 0 takes that table from SCL's registry at
      load and passes it in the task slot.
- **How the app links to it:**
  - The names are one list in `shared/arm_sup_exports.h`.
  - `arm_exports.c` builds the table of addresses, and word 7 of
    `arm_sup`'s vector table points to it.
  - Core 0 links the guest's undefined symbols against that table, which
    it reads from the `arm_sup` image before Core 1 starts.
  - Word 8 is `&g_arm_api`. Core 0 writes it into the app's `__unix_sys`
    at load, so constructors can already print.
- **Mailbox:** the heap bounds, the `.init_array` / `.fini_array` and the
  unwind table go through new fields of the mailbox task slot
  (`rv_task_slot_t`, now 80 bytes with the libraries' fields, checked at compile time in both
  `rv_bridge.h` and `guest_bridge.h`).
- **Memory cost:** `arm_sup` moved to `0x2007A000` and is now 20 KB
  (18,256 bytes used, built with `--gc-sections`).
  - The RISC-V root's RAM in `unix_rv.ld` went from 496 KB to 488 KB.
  - Its µOS++ heap is now 48 KB (`0x2006df70`–`0x2007a000`). That is
    still well above the 16.5 KB at which the root stopped booting.
- **QEMU results:**
  - `cppdemo-arm.elf` reports 0 failed checks, and its heap is fully freed at
    the end.
  - `cppeh-arm.elf` reports 0 failed checks: throw/catch, a 6-frame unwind
    running destructors, rethrow, `dynamic_cast` and `typeid`.
  - An uncaught throw ends the task with -1.

## 5. Side-by-side summary

| | ARM on ARM root | RISC-V on RISC-V root | RISC-V on ARM root | ARM on RISC-V root |
|---|---|---|---|---|
| Kind | native | native | guest (`rv_sup`) | guest (`arm_sup`) |
| Cores | 0 and 1 | 0 and 1 | 1 only | 1 only |
| Threads per app | 2 | 2 | 1 | 1 |
| Scheduling | µOS++, preemptive | µOS++, preemptive | cooperative | cooperative |
| Relocations | `SHT_REL` | `SHT_RELA` | `SHT_RELA` | `SHT_REL` |
| Floats | hardware FPU | libgcc (software) | libgcc (software) | hardware FPU |
| Imports | full C++ runtime (with exceptions), in the OS; its libraries | its libraries; 5 math functions of the OS | its libraries only | full C++ runtime (with exceptions), in `arm_sup` on Core 1; its libraries |
| Constructors / destructors | yes | yes (but no `atexit` import) | yes, run by `rv_sup` (no `atexit` import) | yes |
| Slot heap (`new`, `malloc`) | yes | no | no | yes |
| OS calls | direct | direct | mailbox `0x2007F000` | mailbox `0x2007F000` |
| VRAM traps | MPU, local | PMP, local | PMP on Core 1, served by Core 0 | MPU on Core 1, served by Core 0 |

## 6. Building an app for each ISA

- Every app Makefile in `tests/rp2350-unix-mixt/` includes `elf-app.mk`.
  It sets the compilers (in `xpacks/.bin`) and the flags.
- **Both ISAs:** `-Os -ffreestanding -nostdlib -fno-pic`, a partial link
  (`-r -Wl,--force-group-allocation -T apps/app_elf.ld`), then `objcopy`
  to strip what the loader doesn't use.
- **ARM:** `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
  -mlong-calls`. It links with `libunix/build-arm/`:
  - `crt0-arm.o`;
  - `libunix-arm.a`;
  - `libgcc-app-arm.a` (libgcc without its unwinder: the unwinder lives in
    the OS).
- **RISC-V:** `-march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32
  -mcmodel=medany -mno-relax -msmall-data-limit=0` and no unwind tables. It
  links with `libunix/build-rv/`: `crt0-rv.o`, `libunix-rv.a`, and the
  normal `-lgcc` (it carries the soft-float code).
- **C++:**
  - ARM apps that use the OS runtime (`cppdemo/`, `cppeh/`) use their own
    flags.
  - Apps for both ISAs use `CXX_FLAGS`: no exceptions, no RTTI, no guarded
    statics, no `__cxa_atexit`.
- The OS's built-in apps are built the same way by CMake
  (`cmake/guest-apps.cmake`: `app_elf`, and `libunix-arm` / `libunix-rv`
  in the build folder).

## 7. Putting apps on the card

- **`./shell.sh --app` / `--all`** put apps on the card at build time.
  `--all` takes the `*.elf` and `*.lib` files of the example folders.
- **`./shell.sh --push FILE`** sends one file over the serial line. The
  limit is 40,960 bytes per file, the largest app file + 1 (a library
  built in with `--app` / `--all` may be up to 256 KB).
  - The board has no fixed transfer buffer: `rx` / `tx` borrow the 40 KB
    `image` + `stack0` area of a free process slot.
  - So one of the 4 slots must be free during a transfer.
  - The earlier fixed 40 KB buffer took the RISC-V root's heap down to
    16.5 KB. That was too little for µOS++'s start-up stacks, and the root
    printed nothing.

## 8. What the self-test covers on each root

- **ARM root: 140 checks** with `--all`. They
  include `cppdemo-arm.elf` and `cppeh-arm.elf` (native), `oper-arm.elf` +
  `oper-riscv.elf` (one native, one guest), `uosapi-arm.elf`, the µOS++ API
  (4 checks: the app, its exit, the OS heap unchanged, no thread left),
  the 5 ARM library test apps natively and the 2 RISC-V ones as guests
  (3 checks each, `libraries.md`).
- **RISC-V root: 136 checks** with `--all` (0 skipped). `cppdemo-arm.elf` and
  `cppeh-arm.elf` run as guests on Core 1. `uosapi-arm.elf` is only installed
  (1 check): the RISC-V root has no µOS++ API for apps. The 2 RISC-V
  library test apps run natively, the 5 ARM ones as guests with their ARM
  libraries (3 checks each).
- Each app or library file in the image adds one install check.

## 9. Limitations: why they exist, and how they could be removed

Each limitation below has three parts: what it is, why it exists (the cause
in the code or the hardware), and how it could be removed or relaxed, with
the cost.

### 9.1 Four process slots

- **What:** at most 4 apps at a time by default (`max_procs` and
  `guest_max_tasks` in `os_config.json`: `kMaxProcs`, `RV_MAX_TASKS`).
- **Why:** each slot is a fixed block of SRAM, reserved at build time. It
  holds a 24 KB image, a 16 KB main stack, a 4 KB second stack and its
  bookkeeping, so about 47 KB per slot and 188 KB for all 4, out of
  520 KB of SRAM.
- **How to relax:** more slots cost about 47 KB of SRAM each, which the
  RISC-V root's heap can't spare. A real fix is to allocate slots on
  demand, or to make the image smaller per slot. Both mean changing how
  slots are laid out, and the mailbox (at most 11 guest tasks).

### 9.2 24 KB image, 40 KB area, 40,959-byte file (without PSRAM)

With PSRAM (step 1 of `psram_flash_apps_design.md`) the code goes to the
PSRAM app area and only the globals and the heap use the 24 KB `image`;
the limits below apply when PSRAM is missing, and to the seeded and pushed
files.

- **What:**
  - what the loader places (code, data, bss, unwind table) must fit in
    24 KB (`app_image_kb`);
  - the file itself must be under 40,960 bytes.
- **Why:**
  - `exec` reads the file into the slot's `image` + `stack0`, the 40 KB
    area that comes next, then places it from the start of `image`. The
    file must fit in that area, and the placed part must stay below the
    file.
  - No other buffer is used, so loading costs no extra SRAM.
- **How to relax:**
  - `app_image_kb` is set in `os_config.json`, but every KB more is 4 KB
    of SRAM across 4 slots.
  - Reading the file in pieces (section by section from the SD card) would
    drop the file limit, but the loader needs the whole file in memory
    today.
  - Placing code in PSRAM lifts the 24 KB limit: done when PSRAM is found
    (code runs from the XIP cache; virtual memory cannot hold code).

### 9.3 16 KB stack (4 KB for the second thread)

- **What:** the main thread has 16 KB, the second thread 4 KB
  (`stack0`, `stack1`).
- **Why:** fixed arrays in the slot, like the image. `stack0` is also the
  space the file is read into.
- **How to relax:** bigger arrays, at 4× the cost in SRAM. Big data
  belongs in virtual memory (`mmap`, `sys_vmalloc`) instead.

### 9.4 Two threads per native app

- **What:** `thread_create` gives one extra thread, no more
  (`kMaxThreadsPerProc = 2`).
- **Why:** each thread needs a stack inside the slot, and per-thread state
  (`th[2]`, `eh_globals[2]`) is sized for 2.
- **How to relax:** more stacks in the slot (SRAM), or stacks taken from
  the slot heap. µOS++ itself has no such limit.

### 9.5 Guests: cooperative, no threads, Core 1 only

- **What:**
  - a guest gets no extra thread (`thread_create` returns -1);
  - a guest keeps Core 1 until it calls `yield`, `sleep` or a blocking
    read;
  - all guests share Core 1.
- **Why:**
  - Core 0 must keep the root's ISA, so the other ISA only exists on
    Core 1.
  - The supervisors (`rv_sup`, `arm_sup`) are small on purpose: a simple
    round-robin that switches only when the app calls in, with no timer
    interrupt and no thread support.
- **How to relax:**
  - A timer interrupt in the supervisor would give preemption, at the
    cost of saving full contexts on each tick.
  - Threads for guests would need a second stack per guest and a
    `thread_create` in the supervisor.
  - Both are moderate work in the supervisor alone.

### 9.6 Core 1 leaves the native scheduler while a guest runs

- **What:** when the first guest starts, Core 1 switches ISA and stops
  running native threads. Native apps then share Core 0 only, until the
  last guest ends.
- **Why:**
  - The ISA of a core is fixed until that core restarts (`ARCHSEL`).
  - µOS++ on this root is compiled for one ISA, so it can't schedule
    threads on a core of the other ISA.
- **How to relax:** a scheduler that spans both ISAs would need two kernel
  builds sharing one scheduler state. That is a large project. A cheaper
  middle way: switch Core 1 back between guest bursts, but each switch
  restarts Core 1.

### 9.7 One guest ISA at a time

- **What:** Core 1 runs either guests or native threads, never a mix. On a
  given root the guest ISA is always the other one.
- **Why:** the same as 9.6: one ISA per core at a time.
- **How to relax:** not possible on this chip with two cores.

### 9.8 Virtual memory access from guests is slow

- **What:** each load or store of a guest in `0x60000000`–`0x6FFFFFFF`
  traps. The supervisor decodes the instruction and sends the access to
  Core 0 through the mailbox.
- **Why:**
  - The guest's core can't run the soft-MMU library: that library is in
    Core 0's ISA and holds Core 0's page tables.
  - So every access becomes a round trip between the cores (one RPC per
    value).
- **Partial instruction coverage:**
  - `arm_sup` decodes the common Thumb-16 and Thumb-32 loads and stores,
    LDRD/STRD, LDM/STM, VLDR/VSTR/VLDM/VSTM and the exclusive and
    acquire/release forms.
  - `rv_sup` decodes RV32I, RV32C and RV32A.
  - An access it can't decode (for example a PC-relative load into the
    window) ends the task with exit -99.
- **How to relax:**
  - Use `sys_vread` / `sys_vwrite` for blocks (one call per block). This
    is available now.
  - A small TLB on Core 1 that maps a resident page straight into an SRAM
    frame would avoid most round trips, but both cores would then have to
    keep the page tables in step.
  - New instructions can be added to the decoders one by one.

### 9.9 One mailbox for all guest calls

- **What:** the mailbox at `0x2007F000` holds one request at a time. Core 0
  serves it in bursts of up to 16 requests, then lets its own threads run.
- **Why:** simple and safe. Only one guest runs at a time on Core 1, so
  one request slot was enough.
- **How to relax:** a ring of requests, or an inter-core FIFO interrupt
  instead of polling. The gain is small while guests are cooperative.

### 9.10 RISC-V: soft float, and `printf("%f")` size

- **What:** RISC-V apps do floating point in software. A RISC-V app that
  uses `printf` with `%f` carries about 7 KB of libgcc code, so RISC-V
  apps are 20–30 KB against 5–9 KB for ARM.
- **Why:** Hazard3 has no FPU, and each app links its own libgcc (apps
  share no code).
- **How to relax:**
  - A `printf` without `%f` (a libunix option) would save most of the
    7 KB.
  - Exporting the soft-float routines from the OS, as the ARM root exports
    its C++ runtime, would remove them from every app.

### 9.11 RISC-V apps: no C++ runtime

- **What:**
  - native RISC-V apps import only their libraries and 5 math functions
    of the OS (`sinf`, `cosf`, `logf`, `sqrtf`, `log`); RISC-V guests on
    the ARM root only their libraries (`m-riscv.lib` for math). No `new`,
    no `malloc`, no exceptions, no `atexit`;
  - constructors and `.fini_array` destructors run (natively, and in
    `rv_sup` for guests), but a global object with a destructor needs
    `atexit`, so such an app is refused at load.
- **Why:**
  - Only the ARM root has a C++ runtime for its native apps
    (`ELF_NATIVE_RT`), and now `arm_sup` for ARM guests.
  - Neither the RISC-V root nor `rv_sup` has one yet.
- **How to relax:** the same work as for `arm_sup`:
  - a heap, `atexit` and guards in the RISC-V root and in `rv_sup`, and
    an export table;
  - exceptions would also need RISC-V unwind tables (`.eh_frame`), which
    the apps drop today.

### 9.12 Imports are limited to the export list

- **What:** an app can import only the names in the OS's export table (or
  `arm_sup_exports.h` for ARM guests) and those of its libraries
  (`libraries.md`). Anything else is refused at load.
- **Why:** there is no full libc or libstdc++ behind the apps on purpose.
  Each name exported is code kept in the OS, and each must behave per app
  (heap per slot, exception state per thread).
- **What it means:** header-only C++ works (templates, `<algorithm>`-style
  code). `std::string`, `std::vector` with its out-of-line parts, iostreams
  and the like need library code that isn't exported.
- **How to relax:** export more names, one by one, as apps need them. The
  cost is code size in the OS (or in `arm_sup`, whose area would grow).

### 9.13 At most 16 atexit entries per app

- **What:** a 17th global destructor can't be registered (`atx[16]`).
- **Why:** a fixed array per slot keeps it simple.
- **How to relax:** a bigger array (8 bytes per entry per slot), or a list
  on the slot heap.

### 9.14 No shared libraries, no shared code between apps

- **What:** each app carries all its code (libunix, libgcc). Two apps
  never share code.
- **Why:** `scl::reloc` links one object at a time against the OS only.
- **How to relax:** SCL has a module-set loader (`load_set`) and other
  loaders for shared objects; using them would need a place for shared
  code outside the slots.

### 9.15 First-fit slot heap, and no memory protection between apps

- **What:**
  - the slot heap is a simple first-fit list (no size classes);
  - in SRAM, nothing stops an app from writing into another slot or into
    the OS;
  - no code was found that drops privilege: apps run with the kernel's
    privilege.
- **Why:**
  - The MPU (ARM) and PMP (RISC-V) are used only for the virtual-memory
    trap window.
  - Running apps unprivileged would make every OS call a trap.
- **What is isolated:** each app's virtual memory (`0x6xxxxxxx`) is
  private to it (its own ASID), and shared memory is explicit.
- **How to relax:**
  - MPU/PMP regions per app (its slot only) and unprivileged apps would
    protect the OS, at the cost of a trap per OS call and region
    reprogramming at each switch.
  - A better allocator is easy, but the heap is small.

### 9.16 `rx` / `tx` need a free slot

- **What:** a file transfer over the serial line fails if all 4 slots are
  busy.
- **Why:** to save 40 KB of SRAM, the transfer borrows a free slot's 40 KB
  area instead of having its own buffer.
- **How to relax:** a separate buffer costs 40 KB of SRAM; a streamed
  transfer (write to the card chunk by chunk) needs only a few hundred
  bytes, but the whole-file CRC check would have to be done after
  writing.

### 9.17 The RISC-V root's heap budget

- **What:** the RISC-V root's µOS++ heap is what's left between its
  `.bss` + stacks and `arm_sup`. It is 48 KB now.
- **Why:**
  - Every static buffer, and the `arm_sup` area, comes out of it.
  - µOS++ allocates its 8 KB thread stacks from it before `main`.
  - When it fell to 16.5 KB, the root printed nothing at all.
- **How to relax:** check the heap (`nm`: `_Heap_Limit - _Heap_Begin`)
  after any new static buffer. Smaller default stacks (the ARM root uses
  4 KB) would give some back.

### 9.18 At most 8 unwind tables registered

- **What:** SCL's registry holds at most 8 loaded images' unwind tables
  (`DL_EXIDX_MAX`).
- **Why:** a fixed array in `unwind-find-exidx.c`.
- **How to relax:** it is enough for 4 slots. Raising the constant costs
  20 bytes per entry.

### 9.19 SD card names, and serial speed

- **What:**
  - files on the card have long names (up to 63 characters, any case);
  - `--push` runs at 115,200 baud, sending 64-byte chunks as hex, each
    acknowledged, which is well under the line's 11.5 KB/s raw.
- **Why:**
  - The FAT32 code is small and handles short names only.
  - The serial line is the probe's UART.
- **How to relax:**
  - Long file name support in `fat32` (more code).
  - Binary or base64 chunks would nearly double the speed, and a faster
    baud rate helps if the probe allows it.
  - A card reader is the fast path today.

## 10. Open questions

1. **Global destructors in native RISC-V C++ apps.** With `CXX_FLAGS` the
   compiler registers them with `atexit`. That is an import, and the
   RISC-V root has none, so such an app would fail to load. Should the
   RISC-V root get the same small runtime (heap, `atexit`) as `arm_sup`?
2. **Constructors in RISC-V guests on the ARM root (answered).** `rv_sup`
   runs them now (`rv_task_run`: the libraries' constructors, the app's,
   `app_entry`, then the destructors), since the libraries.
3. **Step 2 memory (answered).** `arm_sup` grew to 18,256 bytes used in a
   20 KB area at `0x2007A000`. The RISC-V root's RAM went from 496 KB to
   488 KB, and its µOS++ heap is now 48 KB (`0x2006df70`–`0x2007a000`):
   enough to boot, but static buffers must stay small (9.17).
