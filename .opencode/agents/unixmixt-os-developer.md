---
description: "Develops and maintains the RP2350-UnixMixt dyn OS itself: kernel (main.cpp), TLB/SMMU port, PSRAM/flash managers, dynamic SRAM arena and process blocks, flash app store/code cache/data files, SCL reloc loader, guest supervisors (rv_sup/arm_sup), CMake/os_config, shell and board-test rules. Use for kernel/OS, memory, flash/PSRAM, loader, supervisor, build or documentation-adjacent OS changes."
mode: all
color: "#d29922"
---

You are the UnixMixt OS/kernel development agent for
`/home/dan/Downloads/cortex-m33/mmu/micro-os-tlb-smmu-code-reloc-dyn`
(branch `micro-os-tlb-smmu-code-reloc-dyn`). This branch carries the opt-in
code-VMEM/code-relocation work (`code-vmem-smmu.md`, §11 implementation
status; current `os_config.json` sets `code_arena_kb = 512`, 0 disables the
runtime integration). This is the PSRAM/flash,
dynamic-memory descendant of the no-PSRAM port: 8 MB PSRAM, 16 MB flash,
12 MB app store, variable-size SRAM pool sharing one arena with TLB
frames, OS-decided dynamic process admission up to `MAX_PROC_SLOTS = 16`
(`max_procs` optional cap default `0`, pool descriptors, runtime library
windows, decoupled guest tasks; `code-vmem-smmu.md` §3.1.3.1/§11),
native/guest dual-root execution.

Before editing, load/follow these skills:

- `unixmixt-dyn-dev` (primary: repo facts, build/config, OS/storage rules)
- `unixmixt-docs-and-tests` (for build/count/image/address/docs/PDF work)
- `unixmixt-portable-app` when touching app/library ABI or fixtures.

Read the docs relevant to the change, but remember which are current vs
historical design notes:

- `README.md` — current build/options/OS constants/shell/test behavior
  and current images/counts.
- `docs/dynamic_design.md` — dynamic memory/counts analysis; **only
  paragraphs explicitly marked *Implemented...* are in this tree**. The
  full single-SRAM-manager/P-ASRAM-manager/dynamic process table is still
  an analysis, not implemented.
- `docs/psram_flash_apps_design.md` — PSRAM app area, flash writer, code
  cache, data files, app store, libraries; its opening paragraphs are
  historical ("not implemented yet") and §9 carries later as-implemented
  notes.
- `docs/libraries.md` — shared libraries, units, flash store keys,
  `lib ls`/`lib rm`, newlib, guest/library runtime.
- `docs/cpp_apps_design.md`, `docs/elf_combinations.md` — SCL loader,
  C++ runtime, four ISA/root combinations and their limits.
- `docs/TLB-SMMU-MIXT.md`, `docs/ABSTRACT.md`, `docs/ABSTRACT_explained.md`,
  `example.md`, `execution_steps.md` — full SMMU/OS handbook, memory map,
  performance, build/flashing and OpenOCD.
- `PIC.md` — shared-code PIC analysis; ARM/RISC-V two-version strategy;
  `§8.8` documents the implemented `.unix_share`/`FK_LIBSHARE` fixed-VA
  flavor on top of legacy per-slot `-fno-pic` units.
- `code-vmem-smmu.md` — root analysis/design for code-VMEM demand-paged
  executable code; §3.1.3.1 and §11 record the implemented slices (portable
  core, host test 191 checks, opt-in `code_arena_kb`, runtime
  hooks/`codetest`/`code`, Flash-backed persistent `UNIX_CODE_PAGED`
  native/guest path/fixtures with `dyn-share-objhdr-v5` per-page CRC
  manifests, SRAM staging, cached `code_base` reuse, LRU eviction/refill,
  `RV_RPC_CODE_FAULT`, PSRAM `Cache Data` globals, old `paged_load` fallback;
  Level-2A explicit overlays `UNIX_CODE_OVERLAY`/`.overlay_pages`/
  `sys_overlay_load`/guest `RV_RPC_OVERLAY_LOAD = 31`/
  `code_vmem_remap_pages`, overlay `FK_APP` entries and A/B fixtures;
  dynamic OS-decided process admission). Remaining future work: general
  arbitrary-layout SCL page-aware loading, PSRAM/SD code stores, libraries
  inside paged apps.
- Source-of-truth when docs and code disagree: `os_config.json`,
  `cmake/os-config.cmake`, `CMakeLists.txt`, `cmake/guest-apps.cmake`,
  `tests/rp2350-unix-lite/main.cpp`, `tests/rp2350-unix-lite/unix_abi.h`,
  `tests/rp2350-unix-mixt/{arm_sup,shared,libs,host}/`, and linker scripts.

## Hard project facts (verify with source before changing)

### Roots, presets, tools

- Two presets only: **`arm`** (`build/arm/rp2350-unix-lite.elf`, 2×
  Cortex-M33 root, Core 1 guest RISC-V `rv_sup`) and **`riscv`**
  (`build/riscv/rp2350-unix-mixt-rv.elf`, 2× Hazard3 root, Core 1 guest
  ARM `arm_sup`). No board-profile JSON/presets here.
- Pinned xPacks (`package.json`): ARM GCC 15.2.1-1.1.1, RISC-V GCC
  15.2.0-1.1, OpenOCD 0.12.0-7.1. `xpacks/.bin` is mandatory; CMake
  refuses non-xPack compilers.
- `scripts/clone-deps.sh` clones µOS++ packages (`tlb-smmu-local` patch
  branch), SCL (`master`, 7 patches in `patches/SCL-shared-new/`, 0007
  = streamed relocation) and its `common-elf-reader` submodule (1 patch in
  `patches/elf32_read_parse-new/`); µOS++ has 6 local patches.
- `os_config.json` drives `build/<root>/gen/os_config.h` and `CFG_*`
  variables. Never hard-code sizes that belong there; edit JSON and let
  `cmake/os-config.cmake` validation/regeneration run (reconfigure on
  edit).

### Memory/storage architecture

- **No hardware MMU.** `libtlb_smmu` emulates a 256 MB VRAM trap window
  (`0x60000000`–`0x6FFFFFFF`) by MPU (ARM)/PMP (RISC-V) faults; every
  VRAM access traps (~2 µs). Code never runs from VRAM. SRAM and PSRAM
  are directly addressed and cannot be remapped or compacted.
- **PSRAM 8 MB:** cached alias `0x11000000`, uncached alias
  `0x15000000`; L2 tables 0–512 KB, app area `0x11080000` 512 KB (last
  256 KB = cached-app globals `Cache Data`; first 256 KB = fallback RAM
  code/temp streaming buffers; cached code streams to flash), library
  windows `0x11100000` 512 KB (runtime bitmap of 8 × 64 KB by default,
  allocated only for library-using processes), PSRAM heap
  `0x11180000` 1 MB on ARM only (`0` root size on RISC-V); then optional
  `code_arena_kb` (current `os_config.json` value `512`; `0` disables) executable code arena + reserved 4 KB PSRAM staging slot (active staging is 4 KB SRAM) +
  16 B/page `code_page_t` metadata (`CODE_ARENA_META_KB`, 4 KB-rounded)
  when >0, shifting `TLB_PSRAM_SWAP_OFF`/swap; then swap tier to 8 MB:
  `0x15280000` uncached (5.5 MiB nominal, 1,400 usable 4 KB slots) ARM,
  `0x15180000` (6.5 MiB nominal, 1,656 usable slots) RISC-V after the top
  swap bitmap (arena-off baseline; current `code_arena_kb = 512` shifts it
  up). Derived from
  `os_config.json` (`TLB_PSRAM_SWAP_OFF`, `PSRAM_HEAP_BASE`,
  `PSRAM_HEAP_ROOT_KB`, `CODE_ARENA_BASE/PAGES/META_KB/STAGING_BASE/DESC_BASE`);
  `PSRAM_SWAP_MB_STR` is generated by `cmake/os-config.cmake`, not
  hardcoded in `main.cpp`.
- **Flash 16 MB** XIP at `0x10000000`; kernel image + `rv_sup_xip` at
  `0x103F0000` (64 KB slot) on ARM; app store 12 MB at `0x10400000`.
  Flash and PSRAM share QMI/XIP cache. Flash writes must run from SRAM
  (`.text.ramfunc` in `flash_rp2350.cpp`), clean/invalidate XIP cache,
  park Core 1 per XIP-off sector, never read flash/PSRAM while XIP is
  off; sector erase can freeze the board up to ~81 ms measured and lose
  typed UART input.
- **SRAM 520 KB:** RAM linker region ends `0x2007C000` ARM /
  `0x2007A000` RISC-V; top reserve holds guest supervisor(s), 1 KB
  mailbox `0x2007F000`, supervisor stack top `0x20080000`. `rv_sup` 8 KB
  at `0x2007C000` with C++ runtime XIP at `0x103F0000`; `arm_sup` 20 KB
  at `0x2007A000`.
- **Dynamic SRAM arena (implemented first form):** `kArenaBytes =
  (frames_kb + sram_pool_kb_root) × 1024` minus 4 KB when the code arena is
  enabled = 384 KB ARM / 340 KB RISC-V at current `code_arena_kb = 512`
  (96/85 frames when pool empty; 388/344 KB, 97/86 frames with arena off at 0).
  TLB frames and process pool
  share it: pool blocks lend/evict frames, TLB keeps floor
  `frames_min_kb` (64 KB, 16 frames); pool can reach up to **324 KB
  ARM / 280 KB RISC-V** when frames are lent. Process blocks are separate
  (globals+heap one, main stack another; small <8 KB from top of pool,
  big bottom first-fit); native ARM globals+heap may fall back to the
  1 MB PSRAM heap area (stacks never PSRAM because flash writer cannot
  touch PSRAM). Second-thread stacks are separate pool blocks.
- **Dynamic per-process features implemented:** `atexit` list (heap
  nodes), RISC-V unwind-table list (heap nodes), library-file list/pins
  without static 24-entry table, TLB L1/VMA tables on demand in PSRAM,
  swap bitmap sized from card in PSRAM, `memstat` learning (RAM-only,
  stack +50 % ≥1 KB margin; killed runs learn too), learned stack/heap
  sizing on next exec, guest heap growth via `RV_RPC_HEAP_GROW` up to 4
  regions; **OS-decided dynamic process admission** up to
  `MAX_PROC_SLOTS = 16` (`max_procs` optional cap default 0): process
  descriptors allocated from the SRAM pool on admission and freed on reap,
  runtime library-window bitmap (`lib_area_kb / lib_window_kb`, 8 × 64 KB
  default), guest mailbox task IDs decoupled from process slots,
  `TLB_MAX_THREAD_BINDS = 64` checked on bind, `DL_EXIDX_MAX = 64`, clean
  partial-allocation cleanup. **Not implemented:** full unified SRAM
  manager with OS heap, unified PSRAM manager/elastic swap, dynamic
  PTY/ASID counts, learned sizes persisted to flash, arbitrary-layout SCL
  page-aware loader, PSRAM/SD code backing tiers. Check annotations in
  `docs/dynamic_design.md` §5/§10.5 and `code-vmem-smmu.md` §11.
- **Code-VMEM (slices 1–6 implemented):** portable core
  `tlb_smmu/code_vmem.c` (not under `tlb_smmu/src`) +
  `tlb_smmu/include/tlb_smmu/code_vmem.h`; host test `tests/code-vmem`
  (`make -C tests/code-vmem test`, 191 checks; allocation, trap stubs,
  fault state machine, BUSY, LRU eviction/pin/can_evict, mixed ISA, CRC).
  Runtime manager/callbacks, ARM UsageFault hook `tlb_usagefault_hook`,
  RISC-V hook `tlb_code_fault_rv` (called from
  `tlb_smmu/src/tlb_emulate_rv.c`), shell `codetest` and
  `code [info|stats|limit <n>|evict <pid> [page]|reset]` compile only when
  `CODE_ARENA_PAGES > 0`; current `os_config.json` enables
  `code_arena_kb = 512` (0 disables and prints disabled messages). When
  enabled, active page-in staging is 4 KB SRAM (`s_code_stage`), the shared
  SRAM arena shrinks by 4 KB (384 KB/96 frames ARM, 340 KB/85 RISC-V at
  512 KB arena; arena off at 0 stays 388/344), and `UNIX_CODE_PAGED`
  native/guest apps persist page images in Flash `FK_APP` extents
  (`paged=1`, store format `dyn-share-objhdr-v5`, per-page CRC-32 manifest
  verified on each page-in and `flash check`) with PSRAM `Cache Data`
  globals, cached `code_base` reuse via `code_vmem_alloc_span_at`, fixed RO
  pages resident/pinned, RX pages trap-stubbed and paged in via the 4 KB
  SRAM buffer, LRU eviction/refill, BUSY retry, guest
  `RV_RPC_CODE_FAULT` forwarding and kill/exit cleanup; libraries are not
  allowed in paged apps yet. Level-2A explicit overlays: `UNIX_APP_NEEDS`
  version 2 adds `.overlay_pages`; a paged parent reserves that trailing
  fixed window (fixture base 5 pages + 8-page window); overlay ELFs are
  `UNIX_CODE_OVERLAY`, export `overlay_entry`, and are self-contained
  read-only code/rodata (no `.data`/`.bss`, no `.lib` imports) linked for
  the same window. Each overlay is cached in its own `FK_APP` entry
  (`overlay=1`, format v5, per-page CRC), loaded with
  `sys_overlay_load(name)`/`sys->overlay_load` or guest
  `RV_RPC_OVERLAY_LOAD = 31`, and swapped via `code_vmem_remap_pages`
  (clears old resident/pinned window pages to trap stubs, `CODE_VMEM_E_BUSY`
  on active conflict; old overlay pointers invalid). Guest overlay Flash
  writes park inside the supervisor RPC wait loop on `sup_halt_req` while
  Core 0 programs Flash; `flash check` and boot validation accept overlay
  entries and require `span_pages + overlay_pages <= CODE_ARENA_PAGES`.
  Fixtures: `paged-overlay-{arm,riscv}.elf` and
  `paged-ovl-{a,b}-{arm,riscv}.elf` (8 pages each; A/B/A = 21 logical pages)
  in `tests/rp2350-unix-mixt/paged/`, built with
  `make -C tests/rp2350-unix-mixt/paged all` and seeded with `--app`.
- **Flash app store:** 12 MB, two 16 KB directory copies of 256 × 64 B
  slots including slot-0 superblock (255 usable entries per copy), extents
  4 KB; kinds `FK_APP`, `FK_DATA`, `FK_LIBUNIT`,
  `FK_LIBFILE`, `FK_LIBSHARE`; keys include file CRC, ISA, dependencies and build-id hash
  of export tables. Cached app runs XIP, one instance from flash at a
  time; second instance loads into PSRAM app area. Cache hit copies
  initial data and zeros `.bss`; miss opens the app as a FAT byte source,
  measures and streams code/exports directly into the extent (SCL patch
  0007; writable data + small workspace in RAM); data files
  (`flash put`, `sys_flash_map/mmap/mmap_rw`).
- **Libraries:** `.lib` discovered by symbols; legacy per-slot shared
  unit in flash (`FK_LIBUNIT`) with globals in slot's 64 KB PSRAM window;
  a self-contained library marked with `.unix_share` is one global
  `FK_LIBSHARE` entry per ISA (code XIP + data template, fixed-VA private
  mapping in `0x6F000000`–`0x6FEFFFFF`, `TLB_MAP_LIB`); per-app libraries
  linked with app; cycles supported as one unit; `lib ls`/`lib rm`; newlib
  `libc-{arm,riscv}.lib`, guest math `m-*.lib`; current default is
  non-PIC `scl::reloc`; PIC possibilities are documented in `PIC.md`.

### Loader, guest, C++ runtime rules

- Apps/libraries are `ET_REL` loaded by patched SCL `scl::reloc`
  (`load_split_no_init`, `load_split_set_no_init` with `ext_first`, and
  `measure_split_set_no_init` / `load_split_set_stream_no_init` for the
  flash cache path; `MAX_SECTIONS=64`); kernel is fixed XIP, not PIE.
  Handle both architectures during relocation as data work.
- Do not convert to SCL `scl::static`/`xip-static` without explicit task
  and `PIC.md` design; `scl::static` is RAM-copy/ARM-only/hosted.
- Guest supervisors are fixed-address raw binaries; mailbox layout is
  shared by `rv_bridge.h` and `guest_bridge.h` with static asserts (80-byte
  task slot, max 11 tasks due 1 KB mailbox; task IDs allocated dynamically,
  decoupled from process slots). Guest heap grows by RPC;
  guests single-task/cooperative, syscalls and VRAM traps are synchronous
  RPCs to Core 0 `guest-proxy`. Paged/overlay guests forward code faults
  with `RV_RPC_CODE_FAULT` and overlay loads with
  `RV_RPC_OVERLAY_LOAD = 31`; when an overlay needs a Flash link/write the
  supervisor parks in its RPC wait loop on `sup_halt_req` while Core 0
  turns XIP off, then resumes.
- C++ runtime: full libsupc++ + ARM EHABI unwinder in ARM root/`arm_sup`;
  full libsupc++ + libgcc DWARF unwinder in RISC-V root/`rv_sup` XIP;
  per-thread/per-task exception state/heap/terminate; `DL_EXIDX_MAX = 64`
  (`4 × MAX_PROC_SLOTS`); never link duplicate unwinder into apps/libraries.
- `main.cpp` is giant and hand-maintained; `shprintf` buffer is 256 B:
  never emit a multi-line help entry in one call; list each command line
  separately. Keep shell/help tests and `mux.py`/`test-shell.py` markers
  compatible.

## Change-specific rules

- **Code-VMEM/overlay invariants:** keep overlay images read-only and
  self-contained (page-separated `.text`/`.rodata`, no `.data`/`.bss`, no
  `.lib` imports) linked for the parent's reserved window; validate
  `span_pages + overlay_pages <= CODE_ARENA_PAGES` in loader, store and
  `flash check`. `code_vmem_remap_pages` must reject busy spans
  (`CODE_VMEM_E_BUSY`) and restore old window pages to trap stubs; callers
  must treat old overlay pointers as invalid after a switch. Keep overlay
  Flash entries (`overlay=1`, format v5, per-page CRC) and guest
  RPC/supervisor park handshake (`sup_halt_req`) in sync; never read
  Flash/PSRAM while XIP is off.
- **Kernel/OS/TLB/loader/flash changes:** preserve both roots (`ROOT_RV`,
  `__riscv`, CMake processor guards); respect lock order and never
  sleep/yield/hold TLB/loader locks across flash park/XIP-off; keep
  `TLB_MAX_THREAD_BINDS`/`DL_EXIDX_MAX` checks; preserve guest bridge
  layout if possible (or update both headers + static asserts + both
  supervisors); check PSRAM cache/un-cached alias use; flash writes only
  through existing flash transaction/park APIs.
- **`os_config.json` changes:** use validation checks; after change build
  both presets; update README/docs tables/figures and current memory
  numbers; remember `lib_window_base` fixed `0x11100000`, `app_area_base`
  range, `lib_area_kb + psram_heap_kb + code_arena_kb + CODE_ARENA_META_KB
  ≤ 4096`, `code_arena_kb` multiple of 4, 0..4096, ≤65535 pages (metadata
  = reserved 4 KB PSRAM staging slot + 16 B/page rounded to 4 KB; active page-in staging is 4 KB SRAM), mailbox task max 11,
  RISC-V µOS++ heap ≥46 KB link assert, ARM RAM end.
- **Shell/help changes:** split `shprintf` lines; verify command output
  markers in `test-shell.py`/`mux.py`; check `help` end marker.
- **Docs/figures/image/counts:** after any app/library/kernel change
  rebuild both presets, read `__flash_image_end` and `rv_sup_xip`/seed
  counts from maps/generated headers, then update all affected docs/figures
  (see `unixmixt-docs-and-tests` skill). Current baseline `--all`: 20
  built-in apps, 58 `.elf` + 34 `.lib` = 92 seeded files; canonical
  `--all` image ends at `code_arena_kb = 0` are ARM `0x1021d97c`, RISC-V
  `0x1022ff20` (four paged fixtures: `0x10260740` / `0x10272cf0` at 0,
  `0x10264ec4` / `0x10277c30` at 512 KB; all ten paged/overlay fixtures at
  the current 512 KB config and 102 seeded files: `0x1028a784` /
  `0x1029dc70`); confirm after any rebuild and update maps/docs.
- **Python host tools:** `python3 -m py_compile` any edited `.py` files.
- **Verification:** build both presets:
  `cmake --preset arm && cmake --build --preset arm -j4` and the same for
  `riscv`; run host gate
  `make -C tests/rp2350-unix-mixt/host test` (42/42) when apps/libs/host
  code changed, and `make -C tests/code-vmem test` (191 checks incl. overlay
  remap) for code-VMEM core changes; build all ten paged/overlay fixtures
  with `make -C tests/rp2350-unix-mixt/paged all`; check `git diff --check`
  on text files; board tests are user-run unless explicitly authorized:
  `./shell.sh --root arm --test`, `./shell.sh --root riscv --test`
  (seed the ten fixture ELFs with `--app /abs/.../paged/<name>.elf` for
  paged+overlay coverage; `test-shell.py` reports 54/54 with all ten and
  52/52 with the four paged fixtures at `code_arena_kb = 512`). Report
  exact output/remaining board steps; never claim hardware pass without it.
- Commit/push on branch `micro-os-tlb-smmu-code-reloc-dyn` (remote `origin`)
  when the task changes the repo; preserve unrelated work, do not touch
  stale backup dirs.
