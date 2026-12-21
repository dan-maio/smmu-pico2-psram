# App / library CMake, Makefile and host-gate checklist (dyn tree)

## Current build categories

This tree (`micro-os-tlb-smmu-code-reloc-dyn`, branch
`micro-os-tlb-smmu-code-reloc-dyn`; code-VMEM slice + Level-2A overlays
`code-vmem-smmu.md` §11, current `os_config.json` sets `code_arena_kb=512`,
0 disables) does **not** have the old
`app_lib`/`lib_*_fiytures`/`math_lib` CMake rules. Current split:

| Category | Built by | Output / use |
|---|---|---|
| Built-in apps (20 total, `BUILTIN_APPS`) | `cmake/guest-apps.cmake` `app_elf()` | `build/<root>/apps/<name>.ELF`; packed into `gen/seed_apps*.h`; selected by `APPS`/`--apps`/`--all` |
| Standalone examples (calc, oper, tpc, tpc-split, cppdemo, cppeh, uosapi, fmap, insram, big) | each folder's `Makefile` including `elf-app.mk` | local `*.elf`; added by `shell.sh --all` via `EXTRA_APPS` |
| Libraries + library test apps | `tests/rp2350-unix-mixt/libs/Makefile` | local `*-arm.lib`, `*-riscv.lib`, test `*.elf`; added by `shell.sh --all` via `EXTRA_APPS` |
| Guest supervisors | `cmake/guest-apps.cmake` `sup_bin()` | `rv_sup.bin`/`rv_sup_xip.bin` (ARM root), `arm_sup.bin` (RV root) |
| Host-Linux gate | `tests/rp2350-unix-mixt/host/Makefile` | `build/host/{bin,lib,obj,run}`; Linux binaries + `.so` fixtures |
| Code-VMEM core host test | `tests/code-vmem/Makefile` | `build/code-vmem-host/test_code_vmem`; `make -C tests/code-vmem test` (191 checks incl. fixed spans, LRU/pin/can_evict, overlay remap, mixed ISA, CRC); core is `tlb_smmu/code_vmem.c` + `tlb_smmu/include/tlb_smmu/code_vmem.h` |
| Paged/overlay fixtures | `tests/rp2350-unix-mixt/paged/Makefile` | `make -C tests/rp2350-unix-mixt/paged all`: four paged + base overlay + A/B overlay ELFs; not in `--all`, seed with `--app` |

## 1. Adding a built-in app

1. Put source under `tests/rp2350-unix-lite/apps/` (ARM) or
   `apps_rv/` (RISC-V) for simple paired apps, or under
   `tests/rp2350-unix-mixt/<area>/` for shared/special apps.
2. Add an entry to `BUILTIN_APPS` in `cmake/guest-apps.cmake`:
   ```cmake
   myapp-arm:myapp_arm:ARM:lite
   myapp-riscv:myapp_rv:RV:lite
   ```
   Fields: `<FAT name>:<build name>:<ISA>:<kind>`.
   - `lite` maps to `tests/rp2350-unix-lite/apps/<build>.c` (ARM) /
     `apps_rv/<build>.c` (RV);
   - `mat` maps to `tests/rp2350-unix-mixt/solver/<build>.c`;
   - `matcpp` maps to `solver/smp_mat_cpp.cpp` (LANG CXX);
   - `shmcpp` maps to `shm_cpp/{prod,cons}.cpp` (LANG CXX).
   Add a new branch in the `foreach (_e ${BUILTIN_APPS})` loop if you
   need a new source path/kind:
   ```cmake
   elseif (_kind STREQUAL "mykind")
     set (_src "${MIXT}/myarea/my.c")
     set (_dep "${MIXT}/myarea/my.h" "${LITE}/unix_abi.h")
     # set (_lang_arg LANG CXX) if .cpp
   ```
3. `app_elf(...)` runs the cross compiler with `ELF_COMMON` (`-Os
   -ffreestanding -nostdlib -fno-pic`), ISA flags (`ARM_ELF_CPU` includes
   `-mlong-calls`; `RV_ELF_CPU` includes `medany -mno-relax
   -msmall-data-limit=0 ...`), language std flags, `-r
   -Wl,--force-group-allocation -T apps/app_elf.ld`, libunix + libgcc
   archives, then strips. It appends to `SEED_APPS`/`SEED_BINS`.
4. `seed-apps.py` embeds the files and checks FAT name (`[A-Za-z0-9_-]+`
   with ≤1 dot, ≤63 chars), no duplicates/`README.TXT`, app max
   the app store size (`CFG_APP_STORE_MB*1024*1024`). `SEED_NAPPS` changes; kernel relinks.
5. Add test expectations in `tests/rp2350-unix-mixt/test-shell.py` /
   `mux.py` if board-tested; add to host gate if portable; update docs/
   figures/counts/image ends.

`APPS` values: `all`, `none`, or names separated by spaces/commas
(case/`.elf` ignored); unknown name fails configure listing known names.
`shell.sh` default passes `APPS=none`; `--all` sets `APPS=all`; `--test
--root` implies `--all`.

## 2. Adding a standalone example

- Copy a template folder and `Makefile` including `../elf-app.mk`
  (e.g. `oper/Makefile` C++ both ISAs; `tpc/Makefile` C threads;
  `calc/Makefile` ARM only; `fmap/Makefile` both ISAs; `shm_cpp` is built
  in CMake as built-in). Use `$(ARM_CC)`/`$(ARM_CXX)`/`$(RV_CC)`/
  `$(RV_CXX)`, `$(ARM_FLAGS)`/`$(RV_FLAGS)`, `$(C_FLAGS)`/`$(CXX_FLAGS)`,
  `$(ARM_LIBS)`/`$(RV_LIBS)`, `objcopy $(ARM_STRIP)`/`$(RV_STRIP)`.
- `shell.sh --all` only invokes an explicit list:
  `calc oper tpc tpc-split cppdemo cppeh uosapi fmap insram big libs`.
  To include a new folder in `--all`, add it to that list in `shell.sh`;
  otherwise use `--app path/x.elf` or CMake `-DEXTRA_APPS`.
- Outputs `*.elf` / `*.full` are gitignored by pattern.

## 3. Adding/changing libraries (`libs/Makefile`)

- Edit `tests/rp2350-unix-mixt/libs/Makefile`:
  - C library: add name to `C_LIBS` and path `SRC_<name> = ...`;
    ARM/RV patterns build `name-arm.lib` / `name-riscv.lib`.
  - C++ no-EH: `CXX_LIBS`; C++ EH: `EH_LIBS` (ARM uses `EH_FLAGS`;
    RISC-V uses `RV_EH_FLAGS` with `app_elf_eh.ld` + `crtbegin-rv.o`
    first/`crtend-rv.o` last).
  - special rules exist for `m-{arm,riscv}.lib` (libm functions, unique
    exports) and `libc-{arm,riscv}.lib` (newlib-nano extraction/syscalls).
  - test app: add to `C_TESTS` or `CXX_TESTS` and source; `all` builds
    `ARM_TESTS`/`RV_TESTS`/`nl-*.elf`; `shell.sh --all` adds all `.lib`
    and `.elf` in `libs/`.
- Library compile/link: no crt0/main, `-r` via `ELF_COMMON`/`ARM_FLAGS`/
  `RV_FLAGS`, link `$(ARM_LIB_LIBS)` or `$(RV_LIB_LIBS)` (libunix +
  libgcc-app without unwinder), strip with `--strip-unneeded -R .comment
  -R .ARM.attributes`/`-R .riscv.attributes`, localize libunix/libgcc
  names with `--localize-symbols=loc-arm.txt`/`loc-riscv.txt`
  (`loc-*.txt` generated from archives via `nm`), plus RV
  `--localize-symbol=__dso_handle` for crtbegin.
- Exports: own source globals only; mark helpers `static`; imports from
  OS/supervisor/other same-ISA library/app; app imports make it per-app;
  cycles treated as one unit; no TLS; constructors/destructors allowed.
- For a host library `.so`, add/update `host/Makefile` rule and link its
  test app; keep source portable under `#ifdef __linux__`/`unix_host.h`.

## 4. Host gate additions

- `host/Makefile`: add app/library binary to `APP_BINS` or `LIB_SOS` +
  `LIB_TEST_APPS`; compile with `$(CC)/$(CXX)` `-O2 -std=gnu11|gnu++20
  -Wall -Wextra -pthread`; include `unix_host.h` under `__linux__`.
- `host/run_host_tests.py`: add finite/marker check or special
  multi-process/key/timeout test (like `shm_cpp`); keep run dir fresh;
  clean `/dev/shm/unixmixt_*` for SHM tests.
- Current gate covers built-in apps, standalone apps, library fixtures
  and library test apps, solvers, and `shm_cpp` variants; expected
  summary is all pass (verified 42 passed / 0 failed; read actual output).

## 5. Verification snippets

```sh
# host gate + code-VMEM core host test
make -C tests/rp2350-unix-mixt/host test
make -C tests/code-vmem test

# both target roots
cmake --preset arm   && cmake --build --preset arm -j4
cmake --preset riscv && cmake --build --preset riscv -j4

# inspect one app/library
B=xpacks/.bin
$B/arm-none-eabi-readelf -h build/arm/apps/oper.ELF | grep -E 'Type|Machine'
$B/arm-none-eabi-readelf -x .unix_needs build/arm/apps/oper.ELF
$B/arm-none-eabi-nm -u build/arm/apps/oper.ELF
$B/arm-none-eabi-nm tests/rp2350-unix-mixt/libs/shp-arm.lib  # T/D/B own, locals lower

# image end / seed count
grep -n '__flash_image_end' build/arm/rp2350-unix-lite.map build/riscv/rp2350-unix-mixt-rv.map
grep -n 'SEED_NAPPS' build/arm/gen/seed_apps.h build/riscv/gen/seed_apps_rv.h

# build paged + overlay fixtures for code-VMEM tests (seed via --app)
make -C tests/code-vmem test
make -C tests/rp2350-unix-mixt/paged all

# board (user runs; close serial readers first; add ten fixture ELFs via --app)
./shell.sh --root arm --test
./shell.sh --root riscv --test
./shell.sh --root arm --mux
./shell.sh --root riscv --mux
./shell.sh --root arm --all
./shell.sh --root arm --push myapp-arm.elf
```

- For `shm_cpp` board test: `spawn shm_cpp_prod-arm.elf
  shm_cpp_cons-riscv.elf`; `--mux` focus the pane before pressing `x`;
  plain shell input goes to root shell; timeout test
  `exec shm_cpp_cons-riscv.elf 150` then `kill`; optional huge fixture:
  `make -C tests/rp2350-unix-mixt/huge`, add with `--app` (not `--all`).
- `--all` current baseline: 20 built-in apps + standalone/library files
  = 58 `.elf` + 34 `.lib` = 92 seeded (`SEED_NAPPS 92u`); image ends at
  `code_arena_kb=0` are ARM `0x1021d97c`, RISC-V `0x1022ff20` (with the four
  paged fixtures added: `0x10260740` / `0x10272cf0` at 0, `0x10264ec4` /
  `0x10277c30` at 512 KB arena; all ten paged+overlay fixtures at 512 KB
  (102 seeded files) end at ARM `0x1028a784` / RISC-V `0x1029dc70`); always
  update from actual builds after changes and
  sweep docs/figures/PDFs. Current `os_config.json` sets
  `code_arena_kb=512`; runtime code-VMEM integration/hooks and
  `codetest`/`code` compile only when `CODE_ARENA_PAGES > 0` (arena >0
  shifts PSRAM swap; 0 prints `codetest`/`code` disabled). Board
  `test-shell.py` reports 52/52 with four paged fixtures and 54/54 with all
  ten paged+overlay fixtures seeded via `--app`.
  `code-vmem-smmu.md` is included in the root `docs/build-pdf.sh` workflow
  (see `unixmixt-docs-and-tests`).
- `--app` optional `huge` fixture is built by `make -C
  tests/rp2350-unix-mixt/huge` (8,000 functions / 32,768-word table;
  306,944 B ARM / 363,616 B RISC-V loaded code; ~574 / ~671 KB `.elf`);
  `--push`/`xfer.py` remains limited to 216 KB.
- Python syntax: `python3 -m py_compile <edited.py>`.
- Diff check text files only:
  `git diff --check -- '*.md' '*.py' '*.c' '*.cpp' '*.h' '*.cmake' Makefile`.
