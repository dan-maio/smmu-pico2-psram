---
name: "UnixMixt Documentation and Test Maintenance"
description: "Keep RP2350-UnixMixt dyn documentation, figures, PDFs, seed/app/library counts and flash image-end addresses consistent; run host-Linux portability tests and guide board tests (mux.py --test, test-shell.py, shell.sh --test) without touching hardware unless authorized. Use for docs/PDF/figure updates, count/address bookkeeping, image changes, host tests, test scripts and release/commit checks."
---

# UnixMixt Documentation and Test Maintenance

Repository:
`/home/dan/Downloads/cortex-m33/mmu/micro-os-tlb-smmu-code-reloc-dyn`
(branch `micro-os-tlb-smmu-code-reloc-dyn`; current work is code-VMEM
slices 1–6 + Level-2A overlays in `code-vmem-smmu.md` §11; current
`os_config.json` sets `code_arena_kb = 512`, 0 disables). For OS/app
changes also load
`unixmixt-dyn-dev` (and `unixmixt-portable-app` for apps/libraries).

## 1. Documentation map

Current docs (root Markdown sources and `docs/*.md`, with generated `.pdf`
via `docs/build-pdf.sh`):

| Path | Contents / when to update |
|---|---|
| `README.md` | Overview, build/flash commands, CMake options, `os_config.json`, shell/test usage, app list/counts, folder layout, troubleshooting |
| `summary.md`, `summary.pdf` | Condensed TLB/SMMU, shared-app, build and run summary |
| `docs/ABSTRACT.md`, `docs/ABSTRACT_explained.md` | Executive summary, SMMU/OS/performance counts, memory maps, app/library lists, glossary |
| `docs/TLB-SMMU-MIXT.md` | Full OS handbook: roots, guests, shell, mux, SMMU, build/OpenOCD, writing apps, troubleshooting |
| `docs/new_app.md` | App rules, host portability, build categories, examples, `exec`/flash cache/data files, C++/EH, µOS++ API, `UNIX_APP_NEEDS`, troubleshooting |
| `docs/cpp_apps_design.md` | ELF app/loader `scl::reloc`, C++ runtime, ARM/RISC-V and native/guest, memory, tests |
| `docs/elf_combinations.md` | Four ISA/root combinations and limits §9 |
| `docs/psram_flash_apps_design.md` | PSRAM app area/flash writer/code cache/data files/store/guests/libraries/µOS++ API; historical intro + as-implemented §9 notes |
| `docs/libraries.md` | `.lib` build/rules, shared units, flash store, newlib, PSRAM, fixtures/tests |
| `docs/dynamic_design.md` | Dynamic SRAM/PSRAM/count analysis; paragraphs marked *Implemented/implemented* reflect current code (including dynamic process admission §5.3, descriptors/windows/guest tasks); §10.5 has latest implemented sizes/learning/arena/guest growth |
| `PIC.md` | Shared-library PIC/GOT/PLT/`scl::static` analysis and ARM/RISC-V two-version strategies |
| `code-vmem-smmu.md` | Root analysis/design for code-VMEM demand-paged executable code; §11 implementation status (portable core, 191-check host test incl. overlay remap, `code_arena_kb`/metadata/swap shift, runtime hooks + `codetest`/`code`, Flash-backed native/guest `UNIX_CODE_PAGED` with CRC manifests, LRU eviction/refill, `RV_RPC_CODE_FAULT`, Level-2A overlays `UNIX_CODE_OVERLAY`/`.overlay_pages`/`sys_overlay_load`/`RV_RPC_OVERLAY_LOAD = 31`/`code_vmem_remap_pages` + overlay `FK_APP` entries/fixtures; §3.1.3.1 dynamic process admission implemented up to `MAX_PROC_SLOTS = 16`) |
| `example.md`, `execution_steps.md` | Worked examples, memory/address explanations, build/flash/setup steps |
| `tests/rp2350-unix-mixt/host/README.md` | Host portability gate and shim rules |
| `tests/rp2350-unix-mixt/shm_cpp/README.md` | C++ SHM pair example |
| `docs/figures/*.svg`, `docs/figures/make-figures.py` | Generated figures/memory maps; regenerate when layout/addresses change. `diagrams/*.dot` and `execution_steps_figures/*.svg` also carry memory/flow labels; keep them in sync with streaming relocation (patch 0007). |
| `docs/build-pdf.sh`, `docs/pdf-style.typ` | PDF generator (pandoc + Typst) and style; root loop includes `summary`, `example`, `execution_steps`, `PIC`, `scl-tlb-smmu-synt`, `code-vmem-smmu`, and regenerates figures/diagrams |

Keep details in detail references:
`../unixmixt-dyn-dev/references/configuration-and-build-reference.md` and
`../unixmixt-dyn-dev/references/runtime-memory-storage-reference.md`.

**Stale-doc caution:** design docs (`psram_flash_apps_design.md`,
`dynamic_design.md`) keep historical analysis sections; use their
*as implemented* / *Implemented* notes for current behavior. `shell.sh`
header still says 18 built-in apps (current 20). Always verify numbers
against current source (`os_config.json`, CMake, maps, generated seed
headers, `main.cpp`) before copying them.

## 2. Source of truth for numbers and addresses

1. `os_config.json` + `cmake/os-config.cmake` → generated
   `build/<root>/gen/os_config.h` / `CFG_*` (pools, stacks, app area,
   library windows, heap, code arena, flash/app store; `PSRAM_SWAP_MB_STR`
   is generated from the swap offset).
2. Build both roots with the intended configuration (verify current
   `os_config.json`: `code_arena_kb = 512`; `0` disables the arena/runtime,
   `APPS=all`, no `EXTRA_APPS`; record which config each baseline uses),
   then read actual:
   - `__flash_image_end` from linker maps:
     `build/arm/rp2350-unix-lite.map`,
     `build/riscv/rp2350-unix-mixt-rv.map`;
   - `.rv_sup_xip` address/size, supervisor bins in `build/arm/apps/`,
     `build/riscv/apps/`;
   - seed count `SEED_NAPPS` + generated arrays in
     `build/arm/gen/seed_apps.h` / `build/riscv/gen/seed_apps_rv.h`;
   - app/library lists from `tests/rp2350-unix-mixt/libs/Makefile`,
     `cmake/guest-apps.cmake`, `shell.sh --all` list and README §7.7.
3. Current baseline (verified 19 Dec 2026):
   - 20 built-in apps; 18 standalone examples; 20 library test apps;
     34 libraries (17 per ISA); `--all` seeds **58 `.elf` + 34 `.lib` =
     92 files** (`SEED_NAPPS 92u`); paged/overlay fixtures are added with
     `--app` (96 files with the four base paged fixtures; 102 files with
     all ten paged+overlay fixtures including `paged-overlay-*` and
     `paged-ovl-{a,b}-*`).
   - Canonical `--all` 92-file baseline at `code_arena_kb = 0`: ARM image
     end `0x1021d97c`; RISC-V `0x1022ff20`. Adding the four paged fixtures
     gives `0x10260740` / `0x10272cf0` at 0 and `0x10264ec4` / `0x10277c30`
     at 512 KB arena; with all ten paged/overlay fixtures at the current
     512 KB config (102 seeded files) the ends are `0x1028a784` /
     `0x1029dc70` (rebuild and read maps after changes).
     `rv_sup_xip` at `0x103F0000` size `0x8448` (33,864 B); `rv_sup.bin`
     5,796 B; `arm_sup.bin` 19,144 B.
   - SRAM arena ARM 384 KB (96 frames) / RV 340 KB (85) at current
     `code_arena_kb = 512` (arena off: ARM 388 KB/97, RV 344 KB/86), floor 64 KB
     (16), max pool 324/280 KB; dynamic process admission up to
     `MAX_PROC_SLOTS = 16` (`max_procs = 0` default optional cap; pool
     descriptors, runtime library windows, decoupled guest tasks;
     `code-vmem-smmu.md` §3.1.3.1/§11); `guest_max_tasks` 6 (1..11,
     independent of `max_procs`); `TLB_MAX_THREAD_BINDS = 64`;
     `DL_EXIDX_MAX = 64`; app area 512 KB; lib windows 512 KB (8 × 64 KB
     runtime pool); PSRAM heap 1 MB ARM; current `code_arena_kb = 512` in
     `os_config.json` gives PSRAM swap 5.0/6.0 MiB, with arena/meta and the
     reserved 4 KB PSRAM staging slot shifting swap; active page-in staging
     is 4 KB SRAM `s_code_stage`, shrinking the shared SRAM arena by 4 KB
     (384 KB/96 frames ARM, 340 KB/85 RISC-V). Arena off (`code_arena_kb = 0`)
     keeps 5.5/6.5 MiB nominal swap (1,400/1,656 usable 4 KB slots after
     top bitmap) and 388/344 KB (97/86 frames); app store 12 MB at
     `0x10400000`.
   - Current memory facts (at 512 KB arena): ARM `.bss` ends `0x2007162c`, heap
     `.heap` `0x20071630`–`0x20079630`, boot stack 8 KB to `0x2007b630`
     (2,512 B spare to `0x2007c000`, plus `rv_sup` at `0x2007c000`);
     RISC-V heap `0x2006cd30`–`0x2007a000`
     = 53,968 B (12 KB main-thread stack from it; peak 45,696 B over
     `--all`).
   - Board boot self-test with `--all` at 512 KB arena + paged fixtures:
     ARM 348 pass / 0 fail / 1 skipped; RISC-V 341–342 pass / 0 fail /
     3–4 skipped (with arena 0 RISC-V `--all`: 321 pass / 0 fail / 4 skipped).
     Always record actual board output.
   - Host gate currently 42 checks (includes the `huge` fixture); the
     portable code-VMEM core host test is `make -C tests/code-vmem test`
     (191 checks incl. overlay remap). Run and report actual summary lines.
   - `test-shell.py` covers shell/FAT32, apps, `shm_cpp` pair, shared
     libraries, paged fixtures + LRU limit + paged-kill checks, overlay
     A/B/A switching and cached reload (52/52 with four paged fixtures;
     54/54 with all ten paged+overlay fixtures seeded via `--app`); `--mat`
     adds 3 long solvers; exact count printed in summary.
4. Do not silently change counts/paths in only one file: grep old values
   and update all affected docs, figure script, generated figures/PDFs.

## 3. Documentation change workflow

1. Edit Markdown source, not generated PDF. If behavior/config changed,
   make code/config change first, build both presets, then update docs.
2. Update all relevant docs/figures where behavior/numbers/addresses
   changed:
   - image end / seed counts: grep old addresses/counts across `README.md`,
     `example.md`, `execution_steps.md`, `docs/*.md`,
     `docs/figures/make-figures.py`, `docs/figures/*.svg`;
   - new/changed shell command, API, app/library, menu/help, PSRAM/flash
     behavior: update README, `new_app.md`, `libraries.md`,
     `psram_flash_apps_design.md`/`dynamic_design.md` notes, `PIC.md` if
     PIC, `code-vmem-smmu.md` if code arena/config/hooks (`codetest`);
     keep lists consistent.
3. Regenerate figures:
   `python3 docs/figures/make-figures.py` (run from docs or as script
   expects; inspect `git diff` for SVGs).
4. Regenerate PDFs with existing convention (`docs/build-pdf.sh`, pandoc
   + typst). The script generates all figures, Graphviz diagrams, and PDFs
   (docs + README + root `summary`, `example`, `execution_steps`, `PIC`,
   `scl-tlb-smmu-synt`, `code-vmem-smmu`). For a single changed doc,
   use the same `pandoc_doc` options from `docs/build-pdf.sh` to avoid
   regenerating unrelated PDFs; if a full run changes unaffected PDFs only
   by metadata/timestamps, restore unaffected generated PDFs rather than
   committing needless binary churn:
   ```sh
   # example single doc (run inside docs/ or adjust paths)
   pandoc PIC.md -o PIC.pdf --pdf-engine=typst --toc \
     -V papersize=a4 -V margin.x=2cm -V margin.y=2cm -V fontsize=10pt \
     -V mainfont="DejaVu Sans" -V codefont="DejaVu Sans Mono" \
     -H docs/pdf-style.typ
   ```
   Root docs loop in `docs/build-pdf.sh` uses `cd "$ROOT"` and
   `docs/pdf-style.typ`; docs loop uses `pdf-style.typ` in `docs/`.
   Check `pdfinfo` pages/title and `pdftotext` for content/no truncation.
5. Check text diff:
   `git diff --check -- '*.md' '*.sh' '*.py' '*.c' '*.cpp' '*.h' '*.cmake' Makefile`
   — do **not** run `git diff --check` across binary PDFs.

## 4. Tests and commands

### Host-Linux portability gate (run locally)

```sh
make -C tests/rp2350-unix-mixt/host          # build apps, .so fixtures, test apps
make -C tests/rp2350-unix-mixt/host test     # run full gate
make -C tests/code-vmem test                 # portable code-VMEM core, 191 checks
```
- `host/unix_host.h` maps libunix: guard `#ifdef __linux__` →
  `host/unix_host.h`, `#else` → `unix.h`; host shim provides pthreads,
  POSIX SHM `/dev/shm/unixmixt_*`, `mmap` `MAP_FIXED` as hint, memory
  copy, files cwd, flash data files from cwd, signal stop, raw tty stdin
  for key input in shm_cpp; not an MMU/guest emulator.
- `run_host_tests.py` tests finite/signal apps, SHM pairs, `shm_cpp`
  producer/consumer loop + timeout reply + `'x'` exit paths both
  directions, solvers (incl. 1000x1000), library fixtures/test apps.
- Editing host app/library sources may require adding to `host/Makefile`
  and `run_host_tests.py`; run `python3 -m py_compile` on edited Python.

### Target builds (both required after firmware/app/lib/config/docs-count changes)

```sh
cmake --preset arm   && cmake --build --preset arm -j4
cmake --preset riscv && cmake --build --preset riscv -j4
```
- Optional full standalone/lib build: `make -C tests/rp2350-unix-mixt/libs`
  etc; `shell.sh --all` does this automatically before CMake.
- Inspect images with `xpacks/.bin/arm-none-eabi-size`, `readelf`,
  map files; check `__flash_image_end` and `rv_sup_xip` fit app store /
  linker asserts.

### Board tests (hardware; user-run unless explicitly authorized)

- Serial port exclusive: close `mux`/`pty`/other readers; one program on
  XV-Link/CMSIS-DAP UART.
- Build/flash/run:
  ```sh
  make -C tests/rp2350-unix-mixt/paged all  # four paged + six overlay ELFs
  ./shell.sh --root arm --mux
  ./shell.sh --root riscv --mux
  ./shell.sh --root arm --test      # build+flash+Test 1/2 and 2/2
  ./shell.sh --root riscv --test
  ./shell.sh --test                 # running board only, no build/flash
  ./shell.sh --push file.elf        # serial copy, no reflash
  ./shell.sh --cmd "free"
  ```
  Add the paged/overlay fixture ELFs with repeated
  `--app /abs/.../paged/<name>.elf` so they are seeded on the card (not in
  `--all`); with all ten `test-shell.py` reports 54/54 (52/52 with four
  base paged fixtures). The boot self-test covers paged/overlay runs when
  the arena is enabled.
- `--test` = `mux.py --test` (windows per app, dynamic exec/kill, SHM
  `ipc0` at `0x6ff00000`, headless `/XXX.TXT`, keyboard `case`, free
  `N/N` 96/96 ARM or 85/85 RISC-V at current `code_arena_kb = 512`; 97/86
  with arena 0; SD errors 0) then `test-shell.py` (shell/FAT32, hello/wait,
  smp kill, prod+cons, `shm_cpp` pair/timeout, vtest, ps/free, line
  editing, 14 shared-library/multi-library app runs (including `shx`) plus
  the concurrent `cb` + `shx` pair for both ISAs; with fixtures also paged
  fixture runs, `code limit` LRU eviction/refill, paged kill cleanup and
  overlay A/B/A switching/cached reload; `--mat` adds 3 long solvers).
- `shell.sh --test` automation can lose typed input during flash erase;
  do not type during cache fill/park (up to ~81 ms sector erase measured).
- In `--mux`, panes have independent scrollback (PgUp/PgDn/wheel) and
  focus (Ctrl-W/F2/click); **focus the app pane before pressing `'x'`**
  for `shm_cpp`; plain shell input goes to root shell.
- When tests are authorized, run them and report exact output/logs;
  otherwise do not claim a board pass without user-reported output; provide
  exact commands and expected `[PASS]`/summary markers.

## 5. Commit / release checks

- Branch `micro-os-tlb-smmu-code-reloc-dyn`, remote `origin`; commit/push
  when task changes repo (follow user scope; do not push unrelated work).
- Preserve unrelated modified files; never delete stale backup dirs like
  `tests/.../solver (copy 1)`.
- Before finishing:
  - host gate + both builds if applicable;
  - Python syntax checks for edited scripts;
  - text diff check only;
  - PDFs/figures regenerated and consistent with Markdown; no stale
    addresses/counts;
  - `git status --short` clean except intended/untracked user files;
  - concise report of changed files, tests run/results, current addresses
    if changed, and remaining board commands.
