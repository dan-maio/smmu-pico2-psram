---
name: "UnixMixt Portable App and Library Integration"
description: "Add or modify UnixMixt shell apps, shared libraries (.lib), standalone examples, built-in CMake apps, host-Linux portability shims and host tests on RP2350-UnixMixt dyn (ARM + RISC-V, PSRAM/flash cache, dynamic SRAM pool, guest fallback). Covers app ABI/libunix, UNIX_APP_NEEDS and memstat learning, guest single-task/RPC rules, PSRAM/flash data APIs, CMake/Makefile wiring, seeding, verification and docs."
---

# UnixMixt Portable App and Library Integration

Companion skills: `unixmixt-dyn-dev` (repository/PSRAM/flash/dynamic OS
rules) and `unixmixt-docs-and-tests` (counts/addresses/docs/host/board
test bookkeeping). Read `unixmixt-dyn-dev` first for build/config rules.

## 1. Read first

- `README.md` §§6.4, 7.5–7.7 (build categories, seed rules, `--all`,
  tests) and §6.6 (memory config).
- `docs/new_app.md` — app ABI, Linux portability §2.1, built-in vs
  standalone categories §2.2, `exec`/flash cache/data files §7, C++/EH
  §12, `UNIX_APP_NEEDS` §13, troubleshooting §14.
- `docs/libraries.md` — `.lib` build, localization, shared units/store,
  guest runtime, newlib, PSRAM windows, fixtures.
- `docs/cpp_apps_design.md`, `docs/elf_combinations.md` — all four
  ARM/RISC-V native/guest combinations and limits.
- `docs/psram_flash_apps_design.md` — PSRAM app area, flash cache/data
  files/store/libraries (see implemented §9 notes).
- `PIC.md` — shared-code PIC constraints/two-version analysis; do not
  switch the loader to PIC/Scl static as a side effect.
- `code-vmem-smmu.md` — root code-VMEM analysis/design + §11 implementation
  status; current `os_config.json` sets `code_arena_kb = 512` (0 disables)
  and has a portable core `tlb_smmu/code_vmem.c` +
  `tlb_smmu/include/tlb_smmu/code_vmem.h`, 191-check host test
  `tests/code-vmem` (incl. overlay remap), runtime hooks/`codetest`/`code`,
  and the `UNIX_CODE_PAGED` single-module native/guest path/fixtures
  (`tests/rp2350-unix-mixt/paged/`: page-separated `paged.c`, normal libunix
  `paged_main.c`, Level-2A base `overlay_main.c` + read-only `overlay_a.c`/
  `overlay_b.c`, persistent Flash-backed page images with per-page CRC
  manifests, cached `code_base` reuse, SRAM staging, LRU eviction/refill,
  guest `RV_RPC_CODE_FAULT`, `RV_RPC_OVERLAY_LOAD = 31`,
  `sys_overlay_load`/`code_vmem_remap_pages`, PSRAM `Cache Data` globals);
  dynamic OS-decided process admission (`MAX_PROC_SLOTS = 16`, `max_procs`
  optional cap default 0) is implemented. Remaining future work: general
  arbitrary-layout SCL page-aware loading, PSRAM/SD code stores, libraries
  inside paged apps.
- `tests/rp2350-unix-mixt/host/README.md`, `host/unix_host.h` — Linux
  portability shim and gate.
- Skill references in this directory:
  - `references/portable-shim-reference.md` — copyable Linux/UnixLite
    platform patterns and host-gate rules.
  - `references/libunix-and-abi.md` — current libunix API, syscall table,
    `.unix_needs`, memory/VRAM/SHM/flash APIs and runtime exports.
  - `references/app-lib-cmake-checklist.md` — current CMake/Makefile
    wiring, seeding and verification snippets.

Reference sources in the tree:

- portable C++ app built for both ISAs from one source:
  `tests/rp2350-unix-mixt/solver/smp_mat_cpp.cpp` (uses
  `solver/mat_common.h`; built-in `smp_mat_cpp_arm/rv`);
- portable C++ ARM/RISC-V shared-memory loop:
  `tests/rp2350-unix-mixt/shm_cpp/{prod.cpp,cons.cpp,shm_cpp.h,README.md}`
  (built-in `shm_cpp_prod-arm`, `shm_cpp_cons-riscv`);
- portable C++/C examples: `oper/`, `tpc/`, `calc/`, `tpc-split/`,
  `cppdemo/`, `cppeh/`, `fmap/`, `insram/`, `big/`, `uosapi/`;
- libraries/test apps: `tests/rp2350-unix-mixt/libs/` and its `Makefile`;
- `tests/rp2350-unix-mixt/host/{Makefile,run_host_tests.py,unix_host.h}`.

## 2. App rules (both ISAs, native and guest)

1. **Entry/format:** `int main (int argc, char** argv)` with libunix
   `unix.h`; build one relocatable ELF (`gcc -r`, `apps/app_elf.ld`,
   `--force-group-allocation`, `-Os -ffreestanding -nostdlib -fno-pic`),
   stripping comments/attributes. File names `name-arm.elf` /
   `name-riscv.elf` (≤63 chars; usual FAT naming).
2. **Flags:** use `tests/rp2350-unix-mixt/elf-app.mk` or
   `cmake/guest-apps.cmake` (`app_elf`) flags exactly:
   - ARM `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
     -mlong-calls`;
   - RISC-V `-march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32
     -mcmodel=medany -mno-relax -msmall-data-limit=0
     -fno-asynchronous-unwind-tables -fno-unwind-tables`;
   - C `-std=gnu11`; C++ `-std=gnu++20 -fno-exceptions -fno-rtti
     -fno-threadsafe-statics -fno-use-cxa-atexit`; add `-fexceptions
     -frtti` and RISC-V `app_elf_eh.ld` + crtbegin/crtend only for C++
     with runtime/exceptions.
   - Do not drop `app_elf.ld`: `scl::reloc` caps sections at 64; script
     merges COMDAT/sections.
3. **Built-in vs standalone:** built-ins are in `BUILTIN_APPS` of
   `cmake/guest-apps.cmake` (kinds `lite`, `mat`, `matcpp`, `shmcpp`);
   they are embedded in firmware/seeded at boot and selected by
   `APPS`/`--apps`/`--all`. Standalone examples (`calc`, `oper`, ...) keep
   their own Makefiles and are only added by `shell.sh --all` or
   `--push`/`--app`; `EXTRA_APPS` seeds them as data. Do not confuse the
   categories.
4. **Host-Linux portability (mandatory for every app/library):**
   ```c
   #ifdef __linux__
   #include "../host/unix_host.h"
   #else
   #include "unix.h"
   #endif

   #ifndef __linux__
   UNIX_APP_NEEDS (.stack = 8192, .heap = 512, .thread_stack = 8192);
   #endif
   ```
   - Shared headers guard `unix_abi.h` inclusion with `#ifndef __linux__`
     / `#else #include <stdint.h>`.
   - Keep target-only checks/behavior in small `#ifdef __linux__` blocks
     (`insram`/`fmap` address checks, `uosapi` RTOS vs std::thread, newlib
     `libc/sys.c` empty host branch); platform helpers (threads, barrier,
     mmap flags, `sys_vread/vwrite`, stop, timing) must have same names on
     both sides. Host `mmap` treats `MAP_FIXED` as hint, `sys_getasid()`
     returns 1, POSIX shm `/dev/shm/unixmixt_*`, host files in cwd,
     `sys_flash_map` reads ordinary files from cwd, stdin non-canonical
     for app key input in shm_cpp.
   - Build/run `make -C tests/rp2350-unix-mixt/host test` before board
     integration. The shim is a portability/logic gate, not MMU/guest/
     flash-store emulator.
5. **Memory / needs / placement (PSRAM dyn):**
   - Defaults 16 KB main stack, 8 KB heap, 4 KB second-thread stack;
     `UNIX_APP_NEEDS` fields order `stack, heap, thread_stack, flags,
     overlay_pages` (ABI v2, 28-byte `.unix_needs`; v1 accepted with
     `overlay_pages = 0`; magic/version emitted by macro), all sizes rounded 32 B, stacks
     capped 64 KB; macro is guarded on Linux.
   - `UNIX_APP_NEEDS` is now a minimum/hint: `memstat` learns actual
     stack/heap use in RAM and gives next runs learned sizes (+50 % stack
     margin ≥1 KB; killed runs learn with larger margin; stack magic
     damage warns and doubles next stack; learned values only grow). Ask
     for realistic minimums, especially guest/thread stacks.
   - With PSRAM and the flash cache, the app file is opened as a FAT
     `byte_source` and code/exports stream into the 12 MB flash store (SCL
     patch 0007); globals stay in PSRAM `Cache Data`. The first 256 KB of
     the PSRAM app area (`0x11080000`) is fallback RAM code/temp workspace,
     not a code-size cap. With PSRAM fallback, globals+heap and main stack
     are separate dynamic SRAM pool blocks; without PSRAM code+globals+heap+
     stack share one block. ARM root can fall back to the 1 MB PSRAM heap
     area for the globals+heap block or a grown heap region. `free` shows
     current gaps/pool/app area/store.
   - `UNIX_CODE_IN_SRAM` forces full app into one SRAM block, never
     cached and cannot use libraries; use for SRAM-speed checks.
   - Paged/overlay apps are opt-in (`UNIX_CODE_PAGED`/`UNIX_CODE_OVERLAY`)
     and use the page-separated fixture Makefile
     (`tests/rp2350-unix-mixt/paged/`): a paged parent reserves
     `.overlay_pages` trailing arena pages as a fixed window; overlay ELFs
     export `overlay_entry`, are self-contained read-only code/rodata (no
     `.data`/`.bss`, no `.lib` imports), and all link for the same window.
     Load with `sys_overlay_load(name)`/`sys->overlay_load`; old overlay
     pointers become invalid after switching. Build all ten fixture ELFs
     with `make -C tests/rp2350-unix-mixt/paged all` and seed with `--app`
     (not in the 92-file default `--all`).
   - Big working sets belong in VRAM (`mmap`, `sys_vmalloc`,
     `.vram_bss`) and copies are bulk `sys_vread`/`sys_vwrite`; direct
     PSRAM globals/heap are allowed (cached alias, slower, shares XIP
     cache). Keep local arrays/stacks modest and declare `.stack` /
     `.thread_stack` for deep paths; no automatic stack-overflow trap.
   - `code_arena_kb` in current `os_config.json` is `512` (`0` disables),
     carving an executable arena + metadata from the swap tier (128 × 4 KB
     pages at 512; shifts PSRAM swap and shrinks the shared SRAM arena by
     4 KB) and enabling `UNIX_CODE_PAGED` paged apps, Level-2A overlays and
     the runtime `codetest`/`code` shell commands (compiled only when
     `CODE_ARENA_PAGES > 0`). Process admission is OS-decided dynamically up
     to `MAX_PROC_SLOTS = 16` (`max_procs = 0` optional cap, pool descriptors,
     runtime library windows, decoupled guest tasks; `code-vmem-smmu.md`
     §3.1.3.1/§11).
   - Guest heap grows via `RV_RPC_HEAP_GROW` up to 4 extra regions, but
     guest stack is fixed per run; guest `malloc`/`new` may still fail if
     pool+PSRAM heap full.
6. **Guests (other ISA on Core 1):**
   - `sys_thread_create()` returns `-1` in guest; apps using threads must
     check and fall back to single-thread path; do not assume join/worker.
   - Guest syscalls and every VRAM access/copy are synchronous RPCs to
     Core 0 `guest-proxy` shared with native apps; use block `vread/vwrite`
     (one per tile/block, not per element), avoid tight printf loops, print
     progress lines for liveness, check `sys_should_stop()`, sleep/yield
     periodically.
   - RISC-V Hazard3 has no FPU: soft-float libgcc; ARM hard FPU.
7. **Progress/stop:** check `sys_should_stop()` in long loops; print
   distinct markers `[TAG] ...` used by tests; long loops in guests need
   visible progress; loops reading keys (`shm_cpp`) exit on `'x'` or kill;
   on host terminal raw input fixed in `unix_host.h`.

## 3. Shared libraries (`.lib`)

- Built by `tests/rp2350-unix-mixt/libs/Makefile` (CURRENT tree), not
  CMake `app_lib`; output `name-arm.lib` / `name-riscv.lib`. A library is
  `-r` relocatable, no crt0/main, links libunix + libgcc-app (without
  unwinder) and localizes those symbols via `--localize-symbols=loc-*.txt`;
  only its own source globals/data stay global.
- Exports = defined global symbols; imports = undefined (OS/supervisor,
  another same-ISA library, or app; app imports force library linked with
  app; cycles one unit). No TLS (`thread_local`/`__thread`). Constructors/
  destructors allowed; ordered dependencies first before app; guest
  supervisor runs them too.
- Don't link `-lm` into general libraries (errno/size); use `m-isa.lib`
  for guest math or OS math functions for native. C++ runtime (`new`,
  `__cxa_*`, `malloc/free`, `__unix_sys`) comes from OS/supervisor.
- C++ without EH flags standard; C++ with EH needs `-fexceptions -frtti`;
  RISC-V also `app_elf_eh.ld` + `crtbegin-rv.o`/`crtend-rv.o` and
  `--localize-symbol=__dso_handle`; test both ISAs and native/guest cases.
- Runtime placement: library files copied to flash `FK_LIBFILE`; shared
  units `FK_LIBUNIT` linked per slot (code XIP in store, globals in the
  process's dynamically allocated 64 KB PSRAM window from the 8-window
  default pool); a self-contained library carrying a non-empty
  `.unix_share` section becomes one global `FK_LIBSHARE` per ISA: flash
  code XIP + page-aligned data template, writable data mapped privately
  at fixed VRAM VA `0x6F001000+` in `0x6F000000`–`0x6FEFFFFF`
  (`docs/libraries.md` §"Globally shared fixed-VA flavor"); per-app
  libraries linked with app extent/globals; `lib ls`/`lib rm NAME`; first
  app/library changed invalidates dependent units/apps; same export name
  in two libs first found wins (keep distinct).
- Host gate builds every fixture as Linux `.so` from same sources and
  links test apps; guard target-only code (e.g. newlib shim).
- PIC/shared-code alternatives: see `PIC.md`. Do not change `.lib`
  ABI, loader or link flags to PIC unless explicitly requested.

## 4. CMake / Makefile integration (summary)

- Built-in app: add entry to `BUILTIN_APPS` in `cmake/guest-apps.cmake`
  (`<FAT>:<build>:<ISA>:<kind>`); add source/kind branch for new layout
  and dependencies; `app_elf()` builds `build/<root>/apps/<name>.ELF` and
  appends to `SEED_APPS`. `APPS=all` includes it; `seed-apps.py` validates
  FAT name, duplicate and max size `CFG_APP_STORE_MB*1024*1024`.
- Built-in library fixtures are **not** in CMake `guest-apps.cmake` here:
  add to `tests/rp2350-unix-mixt/libs/Makefile` (`C_LIBS`/`CXX_LIBS`/
  `EH_LIBS`, `SRC_<name>`, build rules, test app `*_TESTS`), then
  `shell.sh --all` builds `libs/` and adds generated `.lib`/`.elf` as
  `EXTRA_APPS`. If you deliberately add a CMake library rule, update
  README/docs too—do not assume the old `LIB_C_FIXTURES`/`app_lib` exists.
- Standalone app: copy example folder/Makefile, include `elf-app.mk`,
  output local `*.elf`; `--all` adds known folders from the explicit list
  in `shell.sh` (a new standalone folder needs adding to that list or
  `--app`/CMake `EXTRA_APPS`).
- Prebuilt: `./shell.sh --root arm --app path/x-arm.elf` / `--push`
  (serial, no reflash); `EXTRA_APPS` requires absolute paths in CMake;
  names validated, no duplicates/`README.TXT`.

## 5. Verification checklist

1. **Host gate:** `make -C tests/rp2350-unix-mixt/host test` (must
   compile with warnings and pass markers; add new app/library to host
   Makefile/run_host_tests.py if created). For code-VMEM core changes also
   run `make -C tests/code-vmem test` (191 checks incl. overlay remap) and
   `make -C tests/rp2350-unix-mixt/paged all` for the ten paged/overlay
   fixtures.
2. **Both target roots build:**
   ```sh
   cmake --preset arm && cmake --build --preset arm -j4
   cmake --preset riscv && cmake --build --preset riscv -j4
   ```
   (Built-in/seed changes rebuild `gen/seed_apps*.h` and kernel images.)
3. **Inspect ELF:** `readelf -h` REL + ARM/RISC-V; `readelf -x
   .unix_needs` intended sizes/flags; `nm -u` only expected runtime/OS/
   library imports; section count under 64; file size vs limits; for
   libraries `nm` uppercase own exports, localized libunix/libgcc.
4. **Placement/memory:** check `free` conditions in docs; cached app code
   streams from FAT into the flash app store (fallback code must fit the
   PSRAM app area gap or SRAM pool); globals+heap+stack fit pool (ARM
   fallback PSRAM heap); libraries fit 64 KB slot window; seed limit is
   the 12 MB app store; `--push` remains 216 KB.
5. **Guest fallback:** no-thread fallback tested, progress lines present,
   `sys_should_stop()` polled, block VRAM copies, no raw huge stack.
6. **Docs/counts:** if seeded set/counts/image end changes, use
   `unixmixt-docs-and-tests` skill; update docs/figures/PDFs
   (`code-vmem-smmu.md` is in the root `docs/build-pdf.sh` loop).
7. **Python host tools:** `python3 -m py_compile tests/rp2350-unix-mixt/*.py`
   for edited scripts; `git diff --check` on text files only.
8. **Board (user-run unless explicitly authorized):** provide
   `./shell.sh --root arm --test`, `./shell.sh --root riscv --test`, or
   `--mux` + `exec app.elf`; close other serial readers; focus pane in
   `--mux` for key input; when explicitly authorized run and report actual
   output/logs, otherwise don't claim board pass without user output. For
   paged+overlay coverage seed all ten fixture ELFs with repeated
   `--app /abs/.../paged/<name>.elf`; with `code_arena_kb = 512`,
   `test-shell.py` reports 54/54 (52/52 with only four paged fixtures).

## 6. Known traps

- Missing `UNIX_APP_NEEDS` for deep stacks -> silent overflow/corruption;
  learned sizing only adjusts after clean/killed runs and never traps
  overflow automatically.
- `UNIX_APP_NEEDS` not guarded -> host Linux compile fails (`unix.h`
  absent / macro conflict); shared header including `unix_abi.h`
  unguarded -> host compile error.
- Heavy `sys_vread/vwrite`/printf per element in guest -> very slow
  (each RPC); use block copies and periodic progress.
- Busy loop without `sys_should_stop()` -> `kill`/Ctrl-C delay/timeouts.
- `shm_cpp` plain host uses raw terminal; send `'x'` via pty or pipe; on
  board `--mux` input goes to focused pane, not root shell.
- Linking `-lm` into libraries duplicates errno/libm; guest math needs
  `m-isa.lib`; newlib `nl` app uses `libc-isa.lib` and crt0 only.
- New source file may add sections/relocations; keep `app_elf.ld` and
  `-fno-pic` loader contract; RISC-V must keep `-mno-relax` and
  `-msmall-data-limit=0`.
- Seeded app/library names/counts affect `SEED_NAPPS` and image ends;
  rebuilding without updating docs/figures leaves stale addresses.
- `lib`/`flash` cache behavior is build-id/path-dependent: `flash rm`,
  `lib rm`, or changed file/OS rebuilds units/apps; second same-app
  instance while cached runs from PSRAM instead.
- Host gate compiles every fixture as `.so`; target-only constructs must
  be under `#ifndef __linux__`, and host `sys_flash_map` reads files from
  current run directory (e.g. `FMAP.DAT`).
- Paged apps need page-separated layout (`-O2 -falign-functions=4096
  -ffunction-sections`, page-aligned `.rodata`) and no `.lib` imports;
  overlays additionally must be read-only/self-contained (no
  `.data`/`.bss`, no `.lib`), linked for the parent's reserved
  `.overlay_pages` window, and old overlay pointers are invalid after
  `sys_overlay_load` switches the window; `span_pages + overlay_pages`
  must fit `CODE_ARENA_PAGES` (128 at 512 KB).
