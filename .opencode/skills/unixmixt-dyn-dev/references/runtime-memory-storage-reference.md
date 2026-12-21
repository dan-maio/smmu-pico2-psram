# Runtime, memory, PSRAM, flash store and guest reference

Verified against current `tests/rp2350-unix-lite/main.cpp`, `os_config.json`,
`tlb_smmu`, `docs/dynamic_design.md` (implemented annotations),
`docs/psram_flash_apps_design.md`, `docs/libraries.md`, `docs/new_app.md`,
`PIC.md`, `code-vmem-smmu.md` (§11 implementation status) and README. Use
this as a map; re-check source for changes. Branch
`micro-os-tlb-smmu-code-reloc-dyn` carries the code-VMEM slice + Level-2A
overlays; current `os_config.json` sets `code_arena_kb = 512` (0 disables
the runtime integration and restores the non-arena SRAM/swap baseline).

## 1. Hardware and software MMU

- RP2350B (Waveshare RP2350-PiZero), 520 KB SRAM, 16 MB flash, 8 MB QSPI
  PSRAM, 2 cores (Cortex-M33 or Hazard3 chosen per root/guest), no
  hardware MMU.
- `libtlb_smmu` traps VRAM `0x60000000`–`0x6FFFFFFF` (256 MB window; ARM
  MPU or RISC-V PMP No-Access) and emulates load/store/atomic/FPU memory
  ops in the fault handler. Soft TLB (32 entries, 2-way, ASID-tagged);
  L2 page tables (512 KB in PSRAM) plus on-demand per-space L1/VMA tables
  in PSRAM table pool; swap backed by SRAM frames, then PSRAM swap tier,
  then SD partition 2.
- VRAM access ~2 µs hit; **code never runs from VRAM**; code runs from
  SRAM, PSRAM cached alias, or flash XIP. SRAM/PSRAM physical blocks cannot
  move/compact.
- Shared memory `ipc`/named SHM is the top 1 MB of VRAM
  (`0x6FF00000`–`0x6FFFFFFF`), up to 16 named segments, names <24 chars,
  trailing guard page; cross-ISA coherent via RPC/atomic. `shm` output and
  tests use `0x6ff00000`.

## 2. Memory map (current defaults, `--all` baseline)

### SRAM (`0x20000000`, 520 KB)

- Linker `RAM` ends: ARM `0x2007C000` (496 KB); RISC-V `0x2007A000`
  (488 KB). Top reserved:
  - ARM root: `rv_sup` raw 8 KB at `0x2007C000` (entry `0x2007C200`),
    mailbox 1 KB `0x2007F000`, supervisor stack top `0x20080000`;
    `rv_sup`'s C++ runtime is in flash at `0x103F0000` (64 KB slot).
  - RISC-V root: `arm_sup` 20 KB at `0x2007A000`; mailbox `0x2007F000`;
    stack top `0x20080000`.
- Core kernel data: ARM `.data` at `0x20000000`, `.bss` at `0x20007000`,
  ending `0x2007162C`; µOS++ heap 32 KB (`0x20071630..0x20079630`) and
  boot stack 8 KB (`0x20079630..0x2007B630`); 2,512 B spare below
  `0x2007C000` on ARM. RISC-V `.data` around `0x20000290`, `.bss` from
  `0x20007000`, irq/boot stacks (16 KB) then µOS++ heap from `0x2006CD30`
  to `0x2007A000` (53,968 B with the 12 KB main-thread stack; self-test
  peak 45,696 B; link requires ≥46 KB). `s_procs` is a 16-entry pointer
  table (64 B); descriptors (~0.9 KB each) come from the SRAM pool at
  admission.
- **Dynamic arena** (`s_sram`): `kArenaBytes = (FRAMES_KB +
  SRAM_POOL_KB) * 1024` minus 4 KB when `CODE_ARENA_PAGES > 0` (the active
  SRAM `s_code_stage` staging buffer): at current `code_arena_kb = 512` the
  arena is ARM 384 KB (96 frames) / RISC-V 340 KB (85 frames); with 0 it is
  ARM 388 KB (97 frames), RISC-V 344 KB (86 frames). Pool blocks and TLB
  frames share it:
  - TLB always keeps floor `frames_min_kb` 64 KB (16 frames).
  - Pool can grow until max `324 KB ARM / 280 KB RISC-V`; when pool takes
    a block over frames, `tlb_frames_lend` evicts pages (write back if
    dirty, shoot down both cores), preserves pinned frames/floor, and
    `blk_free`/`blk_shrink` return frames.
  - Frame checks (`stale_frames`, `poison_bad`, `tlb_frames_check`) and
    poison-free pattern guard stale frame reuse; `free` shows `Frame chk`.
- **Process memory** (per process):
  - generated code/data: code elsewhere (PSRAM app area/flash) with PSRAM;
    on the cached path globals live in a PSRAM `Cache Data` block (or slot
    library window / fixed-VA VRAM), with heap and main stack as separate
    pool blocks; on PSRAM fallback globals + first heap share one pool block
    and main stack is a separate block; without PSRAM code+globals+heap+stack
    one block;
  - block placement: blocks <8 KB (`kSmallBlk`) from highest fitting gap
    (top); bigger blocks first-fit from bottom; bigger piece first;
  - ARM root only: if pool cannot hold the globals+heap block (fallback)
    or a grown heap region, it may come from the 1 MB PSRAM heap area
    (`0x11180000`); stacks never PSRAM (flash writer cannot access PSRAM
    while XIP off);
  - second-thread stack: separate pool block at `sys_thread_create`, freed
    at join; native heap grows by extra pool blocks (then PSRAM heap on
    ARM), up to 7 growth regions, min 8 KB doubling, returned when free;
  - guest heap starts at its default/declared size (8 KB default) and grows
    via `RV_RPC_HEAP_GROW` up to 4 extra regions, borrowed like native (pool
    then PSRAM heap on ARM), counted/freed at process end;
  - process descriptors now ~0.9 KB ARM / ~0.85 KB RISC-V, allocated from
    the SRAM pool per live process (VRAM L1/VMA tables on demand in PSRAM);
    freed on reap.
- **`memstat` / learned sizes:** `memstat` and end-of-self-test print what
  each app used (main stack, second stack, heap) and what next run gets.
  Measurements are kept in RAM only (lost at boot); learned values only
  grow; clean exits and killed/stopped runs both learn (killed has larger
  margin); stack reserved = peak used +50% (min +1 KB, rounded 256 B,
  above µOS++ minimum), native first heap ≤8 KB capped by peak, guest heap
  sized to peak+margin; if stack bottom magic is damaged, warning and
  doubles next stack. `UNIX_APP_NEEDS` stays a minimum.
- **TLB/swap:** `tlb_g` + per-space L1 (2 KB table from PSRAM table pool
  on first page-table entry), VMA table (one PSRAM table, up to 85 VMAs
  instead of 32) on first mapping; swap bitmap sized from SD card at boot
  and kept at top of PSRAM (up to 32 KB for 1 GB).

### PSRAM (`0x11000000` cached, `0x15000000` uncached; 8 MB)

| Region | Cached address / size | Use |
|---|---|---|
| L2 page tables | `0x11000000`, 512 KB | 256 × 2 KB L2 tables |
| App area | `0x11080000`, 512 KB (`app_area_kb`) | first 256 KB fallback RAM code + temporary stream buffers (FAT cluster map, SCL scratch/sink, exidx); last 256 KB `Cache Data` globals for cached apps; 96-block table, 32 B alignment; `sdbench` can borrow 64 KB. Cached code streams to flash |
| Library windows | `0x11100000`, 512 KB (`lib_area_kb`) | runtime bitmap of `lib_area_kb / lib_window_kb` windows (8 × 64 KB default), allocated only for processes using `.lib` files and freed at exit; header `lib_hdr_t` (528 B) + unit globals first-fit |
| PSRAM heap (ARM only) | `0x11180000`, 1 MB (`psram_heap_kb`) | native/guest heap/globals fallback; RISC-V `PSRAM_HEAP_ROOT_KB=0`, region is swap |
| Code arena | after heap/library area (`CODE_ARENA_BASE`) | current `code_arena_kb = 512` (0 disables): `CODE_ARENA_PAGES` × 4 KB executable pages, then reserved 4 KB PSRAM staging slot (`CODE_ARENA_STAGING_BASE`, unused by active staging) + 16 B/page `code_page_t` metadata (`CODE_ARENA_DESC_BASE`, `CODE_ARENA_META_KB`, 4 KB-rounded); shifts swap tier down; active page-in staging is 4 KB SRAM `s_code_stage`, reducing the shared SRAM arena by 4 KB |
| Swap tier | ARM uncached `0x15280000`, nominal 5.5 MiB (1,400 usable 4 KB slots); RISC-V `0x15180000`, nominal 6.5 MiB (1,656 usable slots) at `code_arena_kb=0`; shifts up when the arena is enabled | PSRAM swap slots; boot-sized bitmap at top of PSRAM takes up to 32 KiB for a 1 GB card; arena-off baseline keeps these addresses valid |

- `app_area_base/align/blocks`, `lib_window_*`, `lib_area_kb`,
  `psram_heap_kb`, `code_arena_kb` are validated by `cmake/os-config.cmake`;
  derived `PSRAM_HEAP_BASE`, `PSRAM_HEAP_ROOT_KB`,
  `CODE_ARENA_BASE/PAGES/META_KB/STAGING_BASE/DESC_BASE`,
  `TLB_PSRAM_SWAP_OFF`; `PSRAM_SWAP_MB_STR` is generated by CMake (not
  hardcoded in `main.cpp`). `code_arena_kb` constraints: multiple of 4,
  0..4096, ≤65535 pages; `lib_area_kb + psram_heap_kb + code_arena_kb +
  CODE_ARENA_META_KB <= 4096`; metadata = reserved 4 KB PSRAM staging slot + 16 B/page rounded
  to 4 KB.
- PSRAM is direct cached memory (slower on XIP-cache miss); it can hold
  fallback-loaded code and data/heap (cached app code streams from FAT to
  flash); not VRAM semantics. PSRAM shares the 16 KB XIP cache with flash.

### Flash (`0x10000000`, 16 MB)

- Kernel image XIP from `0x10000000`; ARM root also embeds `.rv_sup_xip`
  at `0x103F0000` (64 KB slot, currently 0x8448 B).
- Current `--all` kernel ends: canonical 92-file baseline at
  `code_arena_kb = 0` is ARM `__flash_image_end = 0x1021d97c` (`.data`
  load address `0x102170f8`, size `0x6870`); RISC-V `0x1022ff20` (`.data`
  load address `0x102296c0`, size `0x6860`; includes `.eh_frame` and
  `.psram_ram`/data load). Adding the four paged fixtures gives
  `0x10260740` / `0x10272cf0` at 0 and `0x10264ec4` / `0x10277c30` with
  `code_arena_kb = 512`; with all ten paged/overlay fixtures at 512 KB
  (102 seeded files) the ends are ARM `0x1028a784` / RISC-V `0x1029dc70`.
  Re-read from maps after any build.
- App store 12 MB at `0x10400000`–`0x10FFFFFF`:
  - directory: two 16 KB copies of 256 × 64 B slots; slot 0 is the
    superblock, leaving 255 usable entries per copy; per-sector CRC32;
    written alternately; entry `state/CRC` last for power-cut safety;
    last 4 KB sector is scratch;
  - extents: 4 KB aligned, first fit; file data/code pages; last 4 KB of
    store reserved scratch (`kFlashScratchOff`); erase on reuse;
  - entry kinds: `FK_APP` (linked app + per-app libs), `FK_DATA` (data
    file), `FK_LIBUNIT` (linked library unit for one slot), `FK_LIBFILE`
    (raw `.lib` file XIP copy), `FK_LIBSHARE` (global fixed-VA library
    unit); stale entries with an unreadable header/unknown kind are
    dropped at boot before cached apps are counted;
  - keys include name/size/CRC32/ISA, dependency units extent+generation,
    slot where applicable, build-id hash of OS/supervisor export tables;
  - one cached instance of an app runs from flash at a time; second
    instance loads from PSRAM app area; cached app globals single block
    in PSRAM `Cache Data`;
  - paged `FK_APP` entries (`flash_obj_hdr.paged = 1`, store format
    `dyn-share-objhdr-v5`) keep linked page images at `code_off`, the
    initial globals image at `data_off`, and a per-page CRC-32 manifest at
    `page_crc_off`/`page_crc_count`; `code_base`/`rx_pages`/`span_pages`
    describe the arena span; later runs reuse that span via
    `code_vmem_alloc_span_at`, copy globals into the reserved Cache Data
    block, install fixed RO pages resident/pinned (`fixed_map`) and page RX
    pages from Flash through SRAM `s_code_stage` with CRC verification,
    LRU eviction/refill and BUSY retry; guest traps forward via
    `RV_RPC_CODE_FAULT`; ordinary `cache_lookup`/`cache_current` skip paged
    entries; `flash_check` validates paged bounds and every page CRC;
  - overlay `FK_APP` entries (`overlay = 1`, same v5 per-page CRC manifest)
    store read-only overlay images (`UNIX_CODE_OVERLAY`); the parent paged
    app's `UNIX_APP_NEEDS` v2 `.overlay_pages` reserves its trailing arena
    window, and `sys_overlay_load`/guest `RV_RPC_OVERLAY_LOAD = 31` link or
    reuse the overlay entry and call `code_vmem_remap_pages` (old window
    resident/pinned pages return to trap stubs; old overlay pointers
    invalid; `CODE_VMEM_E_BUSY` if active). Guest overlay loads that need a
    Flash write park in the supervisor RPC wait loop on `sup_halt_req`
    while Core 0 turns XIP off; `flash_check` validates overlay entries,
    CRCs and `span_pages + overlay_pages <= CODE_ARENA_PAGES`;
  - cache hit copies initial `.data` from flash to PSRAM globals block,
    zeroes `.bss`, allocates stack/heap, starts entry; miss opens the app
    as a FAT `byte_source`, measures with `measure_split_set_no_init`, and
    streams code/constants/unwind table/exports via
    `load_split_set_stream_no_init` (patch 0007) into the flash extent;
    initial `.data` goes to the PSRAM globals block and the directory entry
    is written last; fallback without the cache links in PSRAM staging;
  - not cached if already running, store full after evicting idle
    entries, or `UNIX_CODE_IN_SRAM`;
  - eviction order when full: cached apps, library file copies, units (not
    in use); units also lazily linked/replaced; `lib rm NAME`,
    `flash rm NAME`, `flash clear`, `flash put`, `flash ls`, `flash test`,
    `flash check`, `flash evtest`, `flash pctest`.
- **Flash writer:** `flash_rp2350.cpp` in SRAM `.text.ramfunc`; saves QMI
  CS0/PSRAM settings, clean XIP cache, boot-ROM flash exit XIP, erase 4 KB
  / program 256 B, restore fast XIP + PSRAM; Core 1 parked per XIP-off
  operation; no flash/PSRAM access while off. Measured one sector op up to
  ~81 ms; UART can lose typed input (~3 ms FIFO) during erase. Guest park
  timeout ~500 ms abandons transaction like power cut; never rely on
  partial write.

### VRAM (`0x60000000`–`0x6FFFFFFF`, 256 MB)

- Per-ASID virtual region; soft TLB/PSRAM/SD tiered swap; code prohibited.
- Apps use `mmap`/`munmap`/`mprotect`/`sys_vmalloc`/`sys_vfree`; VRAM
  bulk copies via `sys_vread`/`sys_vwrite`; `vtest` tests 16 MiB `new[]`
  and 16 MiB `.vram_bss`.
- Data files in flash can map into VRAM:
  `sys_flash_map` -> direct XIP pointer; `sys_flash_mmap` -> read-only
  private VRAM view with `TLB_MAP_DIRECT|PRIVATE` (clean pages dropped, no
  swap writes); `sys_flash_mmap_rw` -> copy-on-write writable view (dirty
  pages swapped); file in flash never changes; `munmap` frees. `fmap`
  example uses `FMAP.DAT`.

## 3. Dynamic features status (implemented vs analysis)

From `docs/dynamic_design.md` and code annotations:

- **Implemented:** `atexit` list from heap (not fixed 16 array);
  RISC-V unwind frame-table list from heap (not fixed 18 array); library
  file scanning table/pin list dynamic (no fixed 24 static SRAM table);
  TLB L1 and VMA tables allocated on demand from PSRAM table pool;
  swap bitmap sized from SD card in PSRAM; shared SRAM arena with
  frames/pool lending, floor, eviction, poison checks; separate
  globals+heap and stack blocks with small-top/big-bottom placement; ARM
  PSRAM heap fallback for globals+heap; `memstat` measurement + learned
  stack/heap sizing (RAM only, not persisted to flash); guest heap growth
  via `RV_RPC_HEAP_GROW`.
- **Code-VMEM (opt-in slice):** portable core `tlb_smmu/code_vmem.c` (not
  `tlb_smmu/src/code_vmem.c`) + `tlb_smmu/include/tlb_smmu/code_vmem.h`;
  host test `tests/code-vmem` (`make -C tests/code-vmem test`, 191 checks).
  Compiled into the kernel only when `CODE_ARENA_PAGES > 0`: code-VMEM
  manager/callbacks, ARM UsageFault hook `tlb_usagefault_hook` (per-core
  `USGFAULTENA` enabled in `tlb_mpu_install`), RISC-V hook
  `tlb_code_fault_rv` called from `tlb_smmu/src/tlb_emulate_rv.c`, shell
  `codetest` (prints disabled message when arena 0), and the
  Flash-backed persistent `UNIX_CODE_PAGED` native/guest path and fixtures
  (`tests/rp2350-unix-mixt/paged/`: page-separated `paged.c`, normal
  libunix `paged_main.c`, Level-2A base `overlay_main.c` with
  `.overlay_pages = 8`, and read-only `overlay_a.c`/`overlay_b.c` images
  marked `UNIX_CODE_OVERLAY` exporting `overlay_entry`; first `exec`
  stream-links directly into an `FK_APP` Flash extent with `paged=1`, store
  format `dyn-share-objhdr-v5` and a per-page CRC-32 manifest verified on
  every page-in and `flash check`; later runs reuse cached `code_base` via
  `code_vmem_alloc_span_at`; fixed RO pages resident/pinned, RX pages
  trap-stub and page in from Flash through 4 KB SRAM `s_code_stage`; LRU
  eviction/refill with `code_vmem_can_evict`, BUSY retry,
  timings/diagnostics; guest traps via `RV_RPC_CODE_FAULT`; globals stay in
  PSRAM `Cache Data`; live span/backing/descriptor freed on exit/kill; old
  PSRAM `paged_load` fallback). Level-2A explicit overlays: base paged app
  reserves trailing window pages via `UNIX_APP_NEEDS` v2 `.overlay_pages`;
  overlay images are read-only/self-contained (no `.data`/`.bss`/`.lib`
  imports), linked for the same window address, cached in own `FK_APP`
  entries (`overlay=1`, format v5, per-page CRC), loaded with
  `sys_overlay_load(name)`/`sys->overlay_load` or guest
  `RV_RPC_OVERLAY_LOAD = 31`, and installed with `code_vmem_remap_pages`
  (rejects busy spans `CODE_VMEM_E_BUSY`; old pointers invalid). Guest
  overlay Flash writes park in the supervisor RPC wait loop on
  `sup_halt_req` while Core 0 turns XIP off; `flash check` validates
  overlay entries and `span_pages + overlay_pages <= CODE_ARENA_PAGES`.
  Fixtures `paged-overlay-{arm,riscv}.elf` (5 base + 8-window pages) and
  `paged-ovl-{a,b}-{arm,riscv}.elf` (8 pages each, A/B/A = 21 logical
  pages) are built with `make -C tests/rp2350-unix-mixt/paged all` and
  seeded with `--app`. Shell `code [info|stats|limit <n>|evict <pid>
  [page]|reset]` and `codetest` are available when enabled; current
  `code_arena_kb = 512` (0 compiles none of the runtime integration and
  gives RISC-V `--all` self-test 321/0/4 skipped). Active SRAM staging
  shrinks the shared SRAM arena by 4 KB when enabled (384 KB/96 frames ARM,
  340 KB/85 RISC-V at 512 KB; 0 stays 388/344 KB). Remaining future work:
  arbitrary-layout SCL page-aware loading, PSRAM/SD code stores, libraries
  inside paged apps and privileged-app hardware W^X.
- **Dynamic process admission (implemented):** `MAX_PROC_SLOTS = 16`,
  optional `max_procs` cap default 0; descriptors from SRAM pool, runtime
  library windows (`lib_area_kb / lib_window_kb`, 8 default), guest mailbox
  tasks decoupled from slots, TLB binds 64 checked on bind, `DL_EXIDX_MAX =
  64`, partial-allocation cleanup, stale cross-build/root Flash entries
  dropped at boot; `--all` spawns 12 concurrent apps on both roots.
- **Still analysis / not implemented:** unified elastic SRAM/PSRAM managers
  with OS heap/L2/app/cache/lib/swap, dynamic PTY/ASID counts, learned
  sizes persisted in code-cache entries, stack overflow trapping via
  PSPLIM/PMP guard, arbitrary-layout SCL page-aware loader, PSRAM/SD code
  backing tiers.
- When editing dynamic memory, read the annotated paragraphs in
  `docs/dynamic_design.md` §5, §10.5 and corresponding `main.cpp`
  constants/functions; update docs only for what is truly implemented.

## 4. Loader, libraries and C++ runtime

- `scl::reloc` patched 0001–0007; apps/libraries ET_REL (`-r`,
  `apps/app_elf.ld`, `--force-group-allocation`), RISC-V `app_elf_eh.ld`
  for EH. `load_split_no_init` splits `SHF_WRITE` data from code/rodata/
  unwind; group `load_split_set_no_init(ext_first=true)` links app and
  libraries; patch 0007 `measure_split_set_no_init` /
  `load_split_set_stream_no_init` streams source-backed code/exidx/exports
  to a run-address sink (flash extent) without a full code buffer; sorted
  ARM `.ARM.exidx` table appended to code; RISC-V `.eh_frame` registered
  per module crtbegin constructor; `module_set` max 16, `MAX_SECTIONS` 64.
- **Streamed SCL loader limits (patch 0007):** freestanding/no heap,
  `MAX_SECTIONS = 64`, `MAX_SET = 16`; one contiguous ascending
  run-address sink (no scatter/back-patch; `.ARM.exidx` appended); caller
  `scratch` ≥32 B, `exidx` scratch 8 B/entry, RAM data area; caller keeps
  source alive for later queries, registers unwind tables, runs
  constructors, commits/rolls back flash transaction; random-access
  `byte_source` only; non-PIC `ET_REL`/supported relocations; fallback
  still reads whole file into RAM. OS limits: 12 MB store shared by code/
  data/scratch (256 × 64 B dir slots incl. superblock = 255 usable entries,
  48 cached apps, 256 KB `Cache Data`),
  seeded `.lib` ≤1 MB, pushed files ≤216 KB, closure ≤15 libs. Loader is
  serialized; cache misses write flash and park Core 1 (~81 ms/sector).
  RISC-V board was confirmed working with the final streaming fix (user
  report); boot self-test/full test run is slow.
- Library lookup order: `__unix_sys` -> OS/supervisor -> shared units
  (exports in flash) -> group modules -> app last. Root library files are
  listed dynamically (no fixed 24-file cap), closure ≤15 libs; cycles one unit; unit is
  per slot; app-importing library linked with app; same symbol duplicate
  first file wins.
- Unit export table `{hash, address, name}`; unit globals get window range
  after 528 B header; constructor/destructor arrays in `lib_hdr_t` in
  slot window; guest `rv_task_slot_t` passes lib header/code/exidx.
- Kernel C++ runtime: full libsupc++, per-thread exception state/heap
  wrappers, terminate ends thread; ARM EHABI (`__gnu_Unwind_Find_exidx`,
  SCL registry `DL_EXIDX_MAX`), RISC-V DWARF (`__register_frame_info`
  wrapped, per-process list, `_Unwind_Find_FDE` wrapped/serialized across
  cores); RISC-V kernel links libsupc++ from `rv32imc/ilp32` multilib.
- `arm_sup` on RISC-V root: 20 KB raw at `0x2007A000`, links libsupc++,
  libc_nano, libgcc, ARM guest C++ runtime, guest task manager; `rv_sup`
  on ARM root: 8 KB raw at `0x2007C000`, its libsupc++/DWARF unwinder/flash
  XIP at `0x103F0000`; `rv_sup_fde/unwind-dw2-fde.o` malloc/free renamed
  to no-op allocator.
- Shared library analysis: `PIC.md` (legacy per-slot `-fno-pic` units,
  plus implemented `.unix_share`/`FK_LIBSHARE` fixed-VA flavor in §8.8;
  ARM could use single-pic-base `r10`/GOT with redesign; RISC-V separate
  version options; `scl::static` not drop-in).

## 5. Shell commands and useful diagnostics

From `help` in `main.cpp`:

- `uname`, `arch`, `ls`, `cat <f>`, `write <f> <txt>`,
  `rm <f|*.LOG>`, `echo <txt>`, `rx <f> <sz>`, `tx <f>`, `free`, `ps`,
  `shm [rm <n>|clear]`, `exec <bin>`, `spawn <b1> [b2..]`,
  `kill <pid|name|all> [...]`, `wait`, `mux [on|off]`, `vtest`,
  `sdbench`, `exit`,
  `flash [ls|test|check|put <f> [name]|rm <name>|clear|evtest|pctest]`,
  `bench <app> [runs]`, `lib [ls|rm <name.lib>]`, `memstat`.
- `free`: SRAM pool/PSRAM heap/TLB frames and `Frame chk` (stale/poison),
  app area, library windows, flash store sizes, swap stats.
- `flash ls`: cached apps/data file/store free; `flash put` copies FAT
  file into app store; `flash rm NAME` drops entry; `flash clear`.
- `lib ls`: library files + store copies + shared units per slot + cached
  apps using libraries; `lib rm NAME.lib`: drops units/bound apps/copies,
  refuses if in use; file on card remains.
- `memstat`: per-app measured stack/heap and next-run granted sizes.
- `bench <app> [runs]`: compares flash-cache vs PSRAM vs SRAM execution
  (if app supports), per docs `results`; useful for code-placement tests.
- `vtest`: 16 MiB `new[]` + 16 MiB `.vram_bss` check.
- `sdbench`: storage speed/PSRAM scratch check.
- `mux on|off`: framed terminal mode; `mux.py --test` drives windows,
  SHM, keyboard, kill; `--mux` pane scrollback independent PgUp/PgDn/wheel.
- `codetest`, `code [info|stats|limit <n>|evict <pid> [page]|reset]`: when
  `code_arena_kb > 0`, probes/diagnoses the arena, LRU limit, evictions,
  timings and failure diagnostics; `codetest` allocates one code-arena page,
  calls it to trigger demand page-in through the UsageFault/RISC-V hook,
  checks the installed value/loads/faults and frees the span; when arena
  is 0 prints `codetest: code arena disabled (set code_arena_kb > 0 in
  os_config.json)`.

## 6. Test suites and expected checks

- **Host-Linux gate:** `make -C tests/rp2350-unix-mixt/host test` builds
  apps/fixtures/test apps as Linux binaries/shared objects with
  `host/unix_host.h`; runs finite apps, signals, SHM pairs, `shm_cpp`
  loop/timeout/'x' exit, solvers (incl. 1000x1000), library tests. Current
  gate has 42 checks (verified 42 passed / 0 failed); run it after every
  app/library/host-shim change.
- **Code-VMEM core host test:** `make -C tests/code-vmem test` builds/runs
  `tests/code-vmem/test_code_vmem.c` against `tlb_smmu/code_vmem.c`
  (191 checks: init, trap stubs, fault/page-in transitions, multi-app
  spans/fragmentation, fixed-base `code_vmem_alloc_span_at`, failures,
  busy/reentrancy, resident marking, LRU eviction/pin/can_evict,
  mixed-ISA spans, overlay-window remapping/replacement/error validation
  and CRC-32 vectors). Does not cover RP2350 cache-maintenance callbacks
  (the board `codetest` probe and the `paged-*.elf`/`paged-main-*.elf`/
  `paged-overlay-*.elf`/`paged-ovl-*-*.elf` fixtures with
  `code_arena_kb = 512`, including cached-entry/overlay reuse after reboot,
  are covered by board tests; see `code-vmem-smmu.md` §11). Build all ten
  fixture ELFs with `make -C tests/rp2350-unix-mixt/paged all` and seed
  them with `--app`.
- **Boot self-test:** runs at boot unless `INTERACTIVE_SHELL=OFF` semantics
  (presets ON runs self-test then shell); prints `[PASS]`/`[SKIP]`/summary
  `checks P pass / F fail / S skipped` + `RESULT: PASS`; groups skip if
  required apps not in image; `--all` at 512 KB arena with paged fixtures
  seeded: ARM 348/0/1 skipped, RISC-V 341–342/0/3–4 skipped; with arena 0
  RISC-V 321/0/4 skipped; step 2 spawns 12 concurrent apps on both roots.
- **Board tests (user-run unless authorized):**
  - `mux.py --test DEV`: windows per app, dynamic exec/kill, SHM/ipc0 at
    `0x6ff00000`, headless quiet app writes `XXX.TXT`, keyboard case app,
    free frames `N/N` (96/96 ARM, 85/85 RISC-V at current
    `code_arena_kb = 512`; 97/97, 86/86 with arena off), SD errors 0.
  - `test-shell.py DEV`: shell/FAT32, hello/wait, smp kill, prod+cons
    SHM, shm_cpp pair, vtest, ps/free, line editing, 14 shared-library
    apps plus the concurrent `cb`+`shx` pair for both ISAs; when the four
    paged fixtures are seeded 52/52, and when all ten paged+overlay
    fixtures are seeded 54/54 (paged runs, `code limit` LRU eviction/refill,
    paged kill cleanup, overlay A/B/A switching and cached reload);
    `--mat` adds `mat-arm`, `mat-riscv`, native `smp_mat_cpp` solver.
  - `shell.sh --root arm|riscv --test` runs both after build/flash or
    reset; `--test` without root attaches to running board (apps must
    already be on card).
- **Standalone app/library build:** Makefiles in `calc/oper/tpc/tpc-split/
  cppdemo/cppeh/uosapi/fmap/insram/big` and `libs/`; `shell.sh --all`
  invokes them; outputs ignored by git (`tests/.../*.elf`, `*.lib`,
  `*.full`, `loc-*.txt`).

## 7. Quick memory budget facts

| Resource | Current value / note |
|---|---|
| SRAM arena | ARM 384 KB (96 frames), RISC-V 340 KB (85 frames) at current `code_arena_kb = 512` (4 KB `s_code_stage` SRAM staging buffer); with 0: ARM 388 KB (97), RISC-V 344 KB (86) |
| TLB floor | 64 KB (16 frames) |
| Max process pool | 324 KB ARM / 280 KB RISC-V |
| Max processes | OS-decided dynamic admission up to `MAX_PROC_SLOTS = 16` (`max_procs = 0` optional cap; pool descriptors ~0.9 KB each); guest tasks `guest_max_tasks` 1..11 decoupled from slots; 12 concurrent apps tested on both roots |
| Default app needs | stack 16 KB, heap 8 KB, thread stack 4 KB; `memstat` learns smaller next run in RAM |
| PSRAM app area | 512 KB (`0x11080000`): 256 KB fallback RAM code/temp stream workspace + 256 KB cached globals |
| Library windows | 512 KB (`0x11100000`): 8 × 64 KB runtime pool (header 528 B + globals), allocated only for `.lib`-using processes |
| PSRAM heap | ARM 1 MB (`0x11180000`); RISC-V 0 (all swap) |
| Code arena | current `code_arena_kb = 512` (0 disables); when >0 adds arena + reserved 4 KB PSRAM staging slot (active staging is 4 KB SRAM, shrinking the SRAM arena by 4 KB) + 16 B/page metadata after heap/library area and shifts swap; 128 × 4 KB pages; `UNIX_CODE_PAGED` spans, Level-2A overlays |
| PSRAM swap tier | 5.5 MiB nominal ARM / 6.5 MiB nominal RISC-V at `code_arena_kb=0` (1,400 / 1,656 usable 4 KB slots after top bitmap; uncached aliases above); shifts up with arena enabled; `PSRAM_SWAP_MB_STR` generated by CMake |
| Flash app store | 12 MB (`0x10400000`): 2×16 KB dirs + extents + scratch |
| Seed limits | app ≤ app store size (`seed-apps.py --max`; kernel image must fit); `.lib` ≤1 MB; fallback RAM load still bounded by free gap/pool; push ≤216 KB |
| Current `--all` | 20 built-in apps; default 58 `.elf` + 34 `.lib` = 92 files; current checked-in ten-fixture build seeds 102 files and image ends ARM `0x1028a784`, RISC-V `0x1029dc70`; `s_procs[16]` pointer table (64 B) + pool descriptors; RISC-V OS heap 53,968 B (peak 45,696 B), 12 KB main-thread stack; `rv_sup_xip` `0x103F0000` (0x8448 B) |


## Shared fixed-VA libraries (this tree)

- Marker: non-empty `.unix_share` ELF section in a self-contained `.lib`.
- Store kind `FK_LIBSHARE` (5), `reserved[0] = 0`; header fields `share_va`,
  `share_bytes`, `has_lib_hdr`; one global entry per ISA/root build, code
  in flash XIP + page-aligned zero-padded data template at `data_off`.
- Fixed VA window: `TLB_LIB_FIXED_BASE = 0x6F000000`,
  `TLB_LIB_FIXED_SIZE = 15 MB` (below 1 MB SHM); page 0 is the per-process
  `__unix_sys` word, data allocations start `0x6F001000`. Auto `mmap`
  skips the window; only `TLB_MAP_LIB` mappings may map in it.
- Process launch maps each unit's data range with
  `TLB_MAP_FIXED|PRIVATE|DIRECT|LIB` from the flash template, maps the
  sys page `ANON`, and `tlb_write`s the native/guest API table pointer.
  Private CoW pages/swap; `tlb_space_destroy` frees them; ARM exidx
  registration is refcounted across native processes.
- Tests: `shc` (+`shc_addr`) and `cppsh` marked; `shx-arm/riscv.elf` and
  `sh-cppsh-arm/riscv.elf`; `sb`/`cb` use mixed legacy + share; self-test
  checks one global entry per ISA, valid fixed VA, global app cache entry,
  private pages in two address spaces, and spawns two different apps
  concurrently (`cb` + `shx`) on the same fixed-VA `shc` entry; host gate
  42/42.
