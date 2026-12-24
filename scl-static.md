---
title: "SCL::static instead of SCL::reloc: an analysis"
subtitle: "Starting from today's model: code and libraries in flash (XIP), big data in VMEM"
date: "24 December 2026"
---

# 1. Question and short answer

Today the OS links every app and its libraries with **`scl::reloc`** at
`exec`: relocatable objects (`ET_REL`) are linked straight into the flash
app store, and the code runs in place from flash (XIP). The question is
whether SCL's **static** loaders could take its place, and what that would
change.

SCL has two static loaders, and they are very different:

| Loader | What it loads | Where the code runs | Verdict here |
|---|---|---|---|
| `scl::static` | a `-fPIC -shared` file (`ET_DYN`) | **RAM**: the whole image is copied into a buffer | **No.** Code in RAM breaks the rule that code runs only from flash. |
| `scl::xip-static` | a split `-fPIC` `.so` built with `-msingle-pic-base -mpic-register=r10` | **flash** (XIP); only the data (GOT, `.data`, `.bss`) is copied to RAM | **Possible on ARM only, after real work.** It is the only static loader that fits the model. |

What `xip-static` would bring, and what it would cost:

| | |
|---|---|
| **Gains** | One flash copy per app file. Today a second running instance gets a second flash copy, and so does each different `exec -l` choice. The code is not relocated at all (it does not depend on where its data is), so a first `exec` no longer links code: it only copies the file into flash and binds a few words. Shared-library data runs at full speed, while today's one-copy shared libraries (`.unix_share`) trap on every write to their data. |
| **Costs** | ARM only: RISC-V has no such loader and no compiler support for it, so the OS would keep `scl::reloc` for RISC-V and carry two loaders. SCL keeps one data copy per module, so it needs a patch before two processes can share a module. The cross-library trampoline repeats a name lookup on every call, and it breaks on functions whose arguments don't all fit in registers. Every app and library would have to be rebuilt as `-fPIC`. The prebuilt `newlib`, `libm`, `libgcc` and `libsupc++` are not PIC. `r10` becomes reserved everywhere an app runs. |

**Recommendation** (Section 9): do not switch the OS to `scl::static`. If
we want the gains above, the cheaper road is **a GOT inside `scl::reloc`**:
compile ARM apps and libraries with `-fPIC -msingle-pic-base` but keep them
as `ET_REL`, let `scl::reloc` build one GOT per app bundle, and give each
process its own data block, with `r10` pointing at it (Section 7). That
keeps exec-time linking, `exec -l`, streaming, and one loader for both
ISAs. The first step is a small ARM prototype that is measured with
`bigcpp`; nothing should change before that.

This document starts from the code-in-flash design (branch `code-in-flash`,
22–23 December 2026). `PIC.md` (21 December) studied the same SCL loaders
for **libraries only**; this analysis covers the whole `exec` path, apps
included, and refers to `PIC.md` for library details.

# 2. Where we start: code in flash with `scl::reloc`

## 2.1 What happens at `exec` today

1. The OS opens the app on the SD card and computes its key: size, CRC-32,
   ISA, the OS build, and the libraries chosen with `exec -l`.
2. **A flash copy with that key exists:** the OS copies its initial globals
   into its fixed globals block (PSRAM `Cache Data`, 256 KB in total; on
   the no-PSRAM boards, the 24 KB SRAM cache-globals region), takes a heap
   and a stack from the SRAM pool, and starts it from flash.
3. **No copy yet:** the OS chooses the libraries the app needs (from their
   symbol tables on the card), then `scl::reloc` links the app and those
   libraries into a free extent of the flash store. The code is streamed
   through a 4 KB sector buffer (`load_split_set_stream_no_init`); no copy
   of the code is ever in RAM.
4. Big data lives in **VMEM** (TLB-SMMU): a 256 MB window per process,
   paged in SRAM frames and swapped to PSRAM and then to the SD card.

The OS uses only this part of `scl::reloc`: `measure_split_set_no_init`,
`load_split_set_stream_no_init`, `module_set`, `module`, `area`,
`stream_layout`, `stream_options`, `stream_sink`, `sym`, `section_range(s)`. Apps are built
with `-fno-pic` (plus `-mlong-calls` on ARM, and `-mcmodel=medany` on
RISC-V).

## 2.2 What is fixed when the link is done

`scl::reloc` writes **absolute addresses** into the code: the flash
addresses of functions, and the RAM addresses of the globals. So a flash
copy works only with **one** globals block. That one fact explains most of
today's limits:

| Today | Why |
|---|---|
| A second running instance of an app gets a **second flash copy** (linked again, written again) | its globals must sit in another block, and the code holds the first block's addresses |
| Each `exec -l` choice gets its own flash copy (the key includes the choice) | the chosen library's addresses are linked into the code |
| A kernel rebuild makes every copy stale | the key includes the OS build: calls into the OS are absolute |
| A library used by apps in different process slots is linked **once per slot** (`FK_LIBUNIT`) | its globals are in that slot's library window |
| The one-copy shared library (`.unix_share`, `FK_LIBSHARE`) keeps its data at a fixed VMEM address per process | the only way to share code without PIC; every write to its data traps in the SMMU (about 2.1 µs each, `libraries.md`) |
| A first `exec` costs 4.6 to 6.6 s for `bigcpp` (`big_code_and_data.md`) | reading the files, linking them, and programming flash; nobody measured how that time splits between the three |

What is **not** a problem today: the code runs at full speed from flash (a
cached run is within 2 % of a first run). Big data in VMEM is the same
whichever loader is used.

# 3. SCL's two static loaders

Both were read from the SCL clone the OS builds with
(`build/xpacks/@dan-maio/SCL-shared-new`, at the 7 patches in
`patches/SCL-shared-new/`).

## 3.1 `scl::static`: the whole image in RAM

`Module::load_file()` / `shlib_loader::load_bin()` copy every `PT_LOAD`
segment (code included) into one RAM buffer, then patch the library's GOT
(`R_ARM_RELATIVE`, `ABS32`, `REL32`, `GLOB_DAT`, `JUMP_SLOT`, TLS) and
**main's** GOT too, with a journal so that `unload()` can undo it. It uses
`std::vector`, `std::string` and `std::unique_ptr`, and handles ARM `ET_DYN`
files only.

This is ruled out by the first rule of the model: code never runs from
SRAM or PSRAM. `PIC.md` §5.1 lists its other conflicts (main's GOT,
hosted C++, no notion of a process slot).

## 3.2 `scl::xip-static`: code in flash, data in RAM

From `include/xip/static/adapter.hpp`, `src/xip/static/adapter.cpp` and
`src/xip/xip-cross-call.c`:

- **The file:** a split `-fPIC` `.so` (`-fpic -msingle-pic-base
  -mpic-register=r10 -mno-pic-data-is-text-relative -shared -T
  xip-split.ld`): one read-execute segment (code and read-only data), and
  one read-write segment (GOT, `.data`, `.bss`), with the virtual address
  equal to the file offset.
- **`r10` = the GOT address.** The module reaches its own globals through
  `r10`, never through an absolute address, so its code does not depend on
  where the data is.
- **Before programming flash** (`bind_host_imports(image, flash_base)`):
  every function import from main (`R_ARM_JUMP_SLOT`) is written into the
  image's **flash** GOT. A PLT stub reads its GOT slot PC-relatively, so
  when it runs from flash it reads the flash copy, never the RAM copy. NOR
  flash can only clear bits after programming, so this binding must happen
  before the write. `load()` refuses a module whose PLT slots are still
  unbound.
- **At load** (`load(blob, m)`): allocate the RW segment in RAM
  (`fw::image_arena()`), copy it, apply the relocations (main's data
  imports go into the RAM GOT), register the unwind table
  (`dl_exidx_register`), and run the constructors from flash with
  `r10 = got_base`.
- **Main's symbols:** from main's `.dynsym` (a `-pie` firmware), or from a
  table given with `set_symtab()`. The OS already has such a table
  (`g_uos_exports`, generated by `cmake/gen-uos-exports.py`).
- **Library → library calls:** the import's GOT slot points at
  `xip_cross_call`, which finds the callee among the loaded modules,
  switches `r10` to the callee's GOT, calls it, and restores the caller's
  `r10`.
- **ARM only:** in SCL, RISC-V relocations exist only in `scl::reloc` (our
  patch 0003).
- **Tested** on this same board, in SCL's own test repo
  (`SCL-TESTS-shared-new`, `pico2-pizero-shared`); not in this OS.

# 4. `xip-static` applied to this OS

## 4.1 The new `exec` flow (ARM)

1. Key = the file's size, CRC-32 and the OS build. **The process and the
   `-l` choice are no longer in the key**: the code is the same for every
   instance and every choice.
2. **Copy exists:** allocate the module's RW segment for this process
   (PSRAM, or SRAM on the no-PSRAM boards), copy it, apply the RW
   relocations, set `r10` for the process's first thread, and start it.
   A second instance does the same with its own RW segment. **No second
   flash copy is made.**
3. **No copy:** copy the file from the card into a flash extent and bind
   its main imports on the way (`bind_host_imports` on each 4 KB sector
   before it is programmed). **The code is not relocated**: the file is
   already position-independent. The library files (`.so`) are handled
   the same way, once each, whatever slot uses them.
4. Big data: unchanged (VMEM).

## 4.2 What it would gain

| | Today (`scl::reloc`) | With `xip-static` (ARM) |
|---|---|---|
| Flash copies of one app | 1 per running instance, and 1 per `exec -l` choice | 1 per file |
| Flash copies of one library | 1 per process slot (`FK_LIBUNIT`), or 1 `FK_LIBSHARE` | 1 per file |
| First `exec` | link app and libraries, then program flash | copy and program flash, binding a few words; no code relocation |
| Shared-library data | full speed per slot; trapped (~2.1 µs per write) for `.unix_share` | full speed, one RW copy per process |
| Start of a second instance | link and write another flash copy | copy RW and relocate it |
| Store key | includes the OS build and the `-l` choice | still includes the OS build: main's imports are bound into flash (Section 5.8) |

# 5. What blocks it, or costs

## 5.1 RISC-V: no loader, no compiler support

`xip-static` handles ARM relocations only. GCC has no
`-msingle-pic-base` for RISC-V: a RISC-V `-fPIC` object reaches its GOT,
its local data and its string literals PC-relatively (`auipc`), so the GOT
must stay at a fixed distance from the code. That rules out a flash code
copy with a per-process GOT in RAM. On top of that, the RISC-V linker here
refuses `-shared` and `-pie` (`PIC.md` §4.2). So **RISC-V apps keep
`scl::reloc`** whatever ARM does, and the OS carries two loaders and two
flash-store formats.

## 5.2 Guests

An app of the other ISA runs on Core 1 under its supervisor (`rv_sup` or
`arm_sup`). An ARM guest on the RISC-V root would need the `xip-static`
relocation and `bind_host_imports` code in the RISC-V root (the parser is
portable C++), and the trampoline on the ARM supervisor side. That is
possible, but it is one more case to build and test; RISC-V guests on the
ARM root stay on `scl::reloc` (5.1).

## 5.3 One data copy per module

SCL keeps one `SModule` per loaded module (one `got_base`), in a global
list (`g_modules`, 8 entries). Loading the same flash blob twice does give
two RW copies, but `xip_cross_lookup` identifies the **caller** by the
flash address of its GOT slot and then takes the **first** module that
matches. With two processes on the same library, the second process's
calls would run with the first process's data. Before two processes can
share a module, SCL needs a patch: a per-process module set, selected by
the current process.

## 5.4 The cross-library trampoline

- **A name lookup on every call:** each library → library call goes
  through `xip_cross_lookup`, which walks the loaded modules, maps the GOT
  slot back to its relocation, and compares symbol names. Nothing is
  cached. For `bigcpp`'s hot paths (CRC-32, LZ, FFT) that is a real cost
  that a link-time binding does not pay.
- **Five or more arguments:** the trampoline pushes 40 bytes (`r4`–`r7`,
  `r10`, `lr`, `r0`–`r3`) before `blx`. A callee that reads arguments from
  the stack (a fifth integer argument, a large structure) would read the
  wrong slots.
- **Per-module `r10`:** `docs/psram_flash_apps_design.md` already rejected
  per-module `r9`/`r10` for this reason. Callbacks, virtual calls,
  function pointers given to the OS, and C++ exceptions can enter a module
  without going through a known PLT slot, and then they run with the wrong
  `r10` (`PIC.md` §5.2, §6.3 option 3).

## 5.5 Prebuilt libraries are not PIC

`libc-arm.lib` is built from the toolchain's `libc_nano`; `libm`,
`libgcc` and `libsupc++` are prebuilt too. None of them is compiled with
`-fPIC -msingle-pic-base`: their code holds absolute addresses of their own
data (such as the newlib reent structure). Under `xip-static`
they could not be shared modules. Either newlib and the C++ runtime are
rebuilt from source with the PIC flags (a new toolchain job), or they stay
linked per app with `scl::reloc` (`PIC.md` §4.3).

## 5.6 The `r10` contract

- **Apps and libraries:** `r10` is reserved (`-mpic-register=r10`). That
  leaves one register fewer for the compiler.
- **The OS (main):** it can be built normally. `r10` is callee-saved under
  the AAPCS, so OS calls return it unchanged, and the context switch
  already saves `r4`–`r11` per thread. SCL calls this "main is r10-free".
- **Every place where the OS enters app code** must set `r10` first:
  thread start (the main thread and `pthread`-style threads), the
  constructors and destructors, `atexit` handlers, and any callback the OS
  makes into the app. The supervisors (`arm_sup`) need the same.
- **C++ exceptions:** unwinding through modules works in SCL
  (`dl_exidx_register`, the trampoline's `.save` directives). Our
  `cppeh` and `bigcpp` cases would still have to be tested.

## 5.7 Build changes

Every ARM app and library would have to be rebuilt as a split
`-fPIC -shared` `.so` (`ET_DYN`, new link script `xip-split.ld`, flags in
SCL's `docs/USING-SHARED-LIBRARIES.md` §6.3), with matching changes to
`cmake/guest-apps.cmake`, every app `Makefile`, `seed-apps.py` (the size
limits) and the self-test. The host build is not affected; it already
builds the libraries as `.so` files.

## 5.8 Flash and the OS build

`bind_host_imports` writes main's function addresses into the flash copy,
so a copy is still bound to one OS build, as it is today. To get rid of
that, OS calls would have to go through a data table instead (a
`GLOB_DAT` import, such as libunix's `__unix_sys` pointer, which lives in
the RAM GOT). Today all of libunix's system calls (`sys.c`, `stdio.c`) go
through `__unix_sys`. A native app's other imports from the OS (the
functions in `g_lib_exports`, the C++ runtime in `g_app_exports`, and the
µOS++ API in `g_uos_exports` / `g_uos_wraps`, all resolved by
`os_resolve`) are direct calls, and those are the part that would change.

## 5.9 `exec -l`

The choice moves from link time to load time: with one flash copy per
file, the `-l` picks decide which loaded module the trampoline finds.
That only works once the per-process module set (5.3) exists.

## 5.10 Size and speed

PIC code reaches a global through the GOT: one load from `[r10, #offset]`,
then the access. Today it is one load from a literal pool, then the
access, so the instruction count is about the same. The differences: the
GOT is in RAM (PSRAM, through the cache) while the literal pool is in
flash (through the XIP cache); `r10` is not available to the compiler; and
calls into other modules go through a PLT stub and, between libraries, the
trampoline. Nobody has measured this on this OS. `bigcpp` (24 checks,
timed parts) is the benchmark to use.

# 6. Summary of the `xip-static` route

| Topic | Effort | Risk |
|---|---|---|
| New ARM loader path in the OS (store format, `bind_host_imports` while streaming, RW per process) | large | medium |
| SCL patch: per-process module set, cached cross-call targets, stack arguments in the trampoline | medium | medium |
| Rebuild all ARM apps and libraries as split `.so`; new link script | medium | low |
| newlib / libm / libgcc / libsupc++ as PIC, or kept per app | large | high |
| `r10` at every OS → app entry; supervisors | medium | high (silent data corruption if one entry is missed) |
| RISC-V: stays on `scl::reloc` | none | two loaders to maintain |

# 7. A third way: a GOT inside `scl::reloc`

The gains in 4.2 come from **position-independent code with a data base
register**, not from the `ET_DYN` format or from SCL's static loader. The
same gains can be had while keeping `scl::reloc` and its `ET_REL` files:

1. Compile ARM apps and libraries with `-fPIC -msingle-pic-base
   -mpic-register=r10 -mno-pic-data-is-text-relative -mlong-calls`, still
   as relocatable objects (`-r`). Their relocations then include
   `R_ARM_GOT_BREL` (the offset of a GOT entry from the GOT start) and
   `R_ARM_GOTOFF32` (the offset of a datum from the GOT start).
2. At link time, `scl::reloc` builds **one GOT for the whole bundle** (the
   app and the libraries it was linked with) and places it at the start of
   the bundle's data block. The code gets only offsets (constants), so the
   flash copy no longer depends on where the data block is.
3. Each process (each instance) gets its own data block: the initial
   `.data`, the GOT (data entries = block address + offset, filled in a
   short loop at start; function entries = flash addresses, the same for
   everyone), and `.bss`. `r10` = the block's address, set at thread start.

| | `xip-static` | GOT in `scl::reloc` |
|---|---|---|
| File format | new (`ET_DYN` split `.so`) | unchanged (`ET_REL`, new compile flags) |
| `exec -l`, library choice from symbol tables, streaming into flash | to be rebuilt around the new loader | kept as they are |
| `r10` | one per module; swapped between libraries by the trampoline | **one per process**: the whole bundle shares one GOT, so no trampoline and no swaps (the "slot-wide `r10`" of `PIC.md` §6.1) |
| Library → library calls | trampoline with a name lookup on each call | direct, resolved at link time |
| One flash copy per | file | app bundle (app and its libraries); instances share it |
| Libraries shared between different apps | yes | no: each app bundle carries its libraries (flash space, not RAM) |
| SCL work | per-process module set, trampoline fixes | GOT relocations (`GOT_BREL`, `GOTOFF32`, `BASE_PREL`) and GOT building in `scl::reloc`; today it handles none of them |
| RISC-V | not possible | not possible either (5.1), but RISC-V simply keeps the same loader with absolute links, so there is still **one** loader |
| Prebuilt non-PIC libraries | must be rebuilt or kept separate | the same problem (5.5): a non-PIC object in a bundle pins that bundle to one data block |

What a GOT in `scl::reloc` still needs, like `xip-static`: the `r10`
contract (5.6), PIC-built newlib or per-app linking of the prebuilt
libraries (5.5), and a measurement (5.10).

# 8. The no-PSRAM boards (Pico 2, WeAct RP2350B)

The same analysis holds, with two differences:

- The RW copies would go to SRAM (the SRAM pool, or the 24 KB
  cache-globals region), which is small. A second instance costs its RW
  size in SRAM instead of a second flash copy. On the 4 MB Pico 2, whose
  app store is only 1 MB, saving flash copies is worth more than on the
  PiZero.
- `xip-static`'s global `image_arena` and its 8-module list are fixed
  sizes that would have to fit the smaller SRAM budget.

# 9. Recommendation

1. **Do not replace `scl::reloc` with `scl::static`**: it runs code from
   RAM.
2. **Do not adopt `scl::xip-static` as it stands**: it is ARM only, keeps
   one data copy per module, and needs a trampoline (with a name lookup on
   every call) for every library → library call, plus a second loader for
   RISC-V.
3. **If the gains are wanted** (one flash copy per app whatever the
   instances and `-l` choices, no code relocation at `exec`, full-speed
   shared data), take the GOT in `scl::reloc` (Section 7), ARM first, as an
   optional flavor that the OS detects in the object (GOT relocations
   present): ARM files built without it, and RISC-V, keep today's path.
4. **First step, before deciding:** a prototype on the PiZero, ARM root.
   - Add `GOT_BREL`, `GOTOFF32` and `BASE_PREL` with a bundle GOT to
     `scl::reloc` (a new SCL patch, 0008).
   - Build `hello` and `calc` with the PIC flags. Run two instances from
     one flash copy, and check each instance's data.
   - Build `bigcpp` (app and libraries, without newlib for a start) both
     ways. Compare run time, code size and first-`exec` time.
   - Keep or drop it on those numbers. Port to the Pico 2 repo only after
     that.
5. Independent of this: the comment above `cache_build` in
   `tests/rp2350-unix-lite/main.cpp` still says "1: not cached (fall
   back)". There is no fallback since the RAM loader was removed, so it
   should say that 1 refuses the exec.

# 10. Sources

- SCL: `include/static/shlib-loader.h`, `src/static/*`,
  `include/xip/static/adapter.hpp`, `src/xip/static/adapter.cpp`,
  `src/xip/xip-cross-call.c`, `src/xip/relocate.cpp`,
  `src/reloc/reloc-loader.cpp`, `common-elf-reader/include/loader/arm-reloc.hpp`,
  `docs/USING-SHARED-LIBRARIES.md` (§1.2, §2.3, §2.4, §6.3).
- This repo: `tests/rp2350-unix-lite/main.cpp` (`cache_build`, the store
  keys), `cmake/guest-apps.cmake` (build flags), `docs/big_code_and_data.md`
  (model and benchmarks), `docs/libraries.md` (store entries, fixed-VA
  cost), `PIC.md` (the library-level study), `docs/psram_flash_apps_design.md`.
