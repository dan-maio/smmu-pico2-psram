---
title: "Real-Application Software MMU Suite on the Pi-Zero RP2350B"
subtitle: "Design, memory layout and measured hardware results for tests/rp2350-pizero-app"
date: "14 December 2026"
---

# 1. Overview

`tests/rp2350-pizero-app/` is a bare-metal real-application suite built on top
of the `smmu` software MMU (`docs/SOFTWARE-MMU.md`) for the **Pi-Zero RP2350B**
(dual Cortex-M33, 520 KB SRAM, 16 MB QSPI flash, 8 MB QSPI PSRAM on GPIO47).

Whereas `bench/rp2350-pizero/` measures micro-costs and `tests/rp2350-pizero/`
verifies instruction emulation and API primitives, `tests/rp2350-pizero-app/`
demonstrates **three complete embedded applications** whose combined working
sets exceed SRAM by up to **8×**, exercising every tier of the hybrid MMU
design on real hardware:

1. **App 1 — 4 MB RGB565 Tile Compositor & 3×3 Filter Engine**
   Two `1024 × 1024` RGB565 framebuffers (2 MB input + 2 MB output = 4 MB
   virtual memory over 160–192 KB of SRAM frames) plus a 256 KB read-only
   flash tile atlas, combining Tier B pinned blits/filtering, Tier C sparse
   vector drawing through ordinary C pointers, and copy-on-write (CoW) tile
   patching with factory reset.
2. **App 2 — Multi-Tenant Isolated Telemetry Key-Value Database (12.5 MB Overcommit)**
   Two private address spaces (`edge-A` and `edge-B`) mapping **identical
   virtual addresses** (`0x60000000` 6 MB sparse time-series arena,
   `0x60600000` 4 KB unmapped guard page, `0x60601000` 256 KB open-addressed KV
   sensor index = **12.5 MB combined > 8 MB physical PSRAM + 520 KB SRAM**)
   and sharing a global read-only flash calibration LUT (`0x607E0000`).
3. **App 3 — 48 kHz Polyphonic Flash-Wavetable Synth & Software Watchpoints**
   A 512 KB flash bank of 16 high-resolution Q15 waveforms rendered at 48 kHz
   across 4 simultaneous voices (128 KB active working set) in both Tier C
   (transparent C pointers) and Tier B (`smmu_pin()`), plus a live patch
   switch and an unlimited software write-watchpoint debugger beyond the
   Cortex-M33's 4 hardware DWT comparators.

All four hardware builds (**4 KB / 1 KB pages × 150 MHz / 250 MHz**) pass
**92/92 checks** with **0 flash verify retries** and **0 leaked frames or swap
slots**.

## 1.1 In Plain English: What Each App Does and Why It Needs `smmu`

The Pi-Zero RP2350B has **520 KB of fast internal SRAM**, **16 MB of Flash**
(great for read-only data, unsuitable for frequent writes because it is slow
and wears out), and **8 MB of memory-mapped QSPI PSRAM** (`0x11000000` cached
through a 16 KB XIP cache, `0x15000000` uncached). For a single, plain large
buffer with no isolation or special protection, putting an array directly in
PSRAM is simpler and faster than emulating accesses through `smmu` (see
section 1.2). What `smmu` adds are the virtual-memory features that flat
SRAM and PSRAM cannot provide on their own: private address spaces,
overcommit, demand-paged Flash Copy-on-Write, software-managed SRAM caching
larger than the 16 KB XIP cache, guard pages, and portability to boards that
have no memory-mapped PSRAM at all.

Here is what each app in this suite does and what `smmu` gives it:

- **App 1 — 2D Image Compositor & Filter (`app-compositor.c`):**
  - *What it does:* Builds a `1024 × 1024` color picture (2 MB) from small
    `32 × 32` sprites stored in Flash, draws lines, boxes, and circles on top,
    applies a 3×3 blur filter to produce a second `1024 × 1024` output picture
    (another 2 MB), and lets you edit sprites in place and then reset them back
    to their factory Flash copy.
  - *Why it needs `smmu`:* The 4 MB working set is ~8× larger than SRAM, while
    hot pinned rows and sprite tiles are cached in **160–192 KB of internal
    SRAM** (10–12× larger than the 16 KB XIP cache) and written back through
    uncached PSRAM at 28–32 MB/s instead of suffering 8–10 MB/s cached PSRAM
    write-allocate stalls. Vector drawing uses plain C array indexing
    (`fb[y * 1024 + x] = color`), and editing a Flash sprite uses
    **Copy-on-Write (CoW)**: untouched sprites stay in Flash (0 bytes of
    PSRAM), only edited pages go to PSRAM, and unmapping instantly performs a
    "factory reset".
- **App 2 — Two Isolated Sensor Databases (`app-telemetry.c`):**
  - *What it does:* Runs two separate "tenants" (`edge-A` and `edge-B`) that
    both log sensor readings and maintain a per-sensor min/max/average lookup
    table, while sharing a read-only temperature calibration table in Flash.
  - *Why it needs `smmu`:*
    1. *True isolation:* Both tenants run the **exact same C code** against the
       **exact same virtual addresses** (`0x60000000` and `0x60601000`), yet
       neither can see or corrupt the other's data.
    2. *Overcommit beyond physical PSRAM (pay only for what you touch):* Both
       tenants reserve **12.5 MB** in total (6.25 MB each) — larger than the
       board's entire 8 MB PSRAM + 520 KB SRAM — and write sparse checkpoints
       all the way to byte `+6 MB - 16 B`, yet `smmu` only allocates SRAM and
       PSRAM swap for pages that are actually touched (**356–536 KB swap**).
    3. *Guard pages & read-only protection:* An unmapped 4 KB hole sits at
       `0x60600000` between the 6 MB arena and the lookup table, catching any
       buffer overrun immediately, and the shared Flash calibration table
       rejects accidental writes.
- **App 3 — 48 kHz Audio Synthesizer & Software Watchpoints (`app-synth.c`):**
  - *What it does:* Plays a 4-note chord at 48 kHz from a **512 KB Flash bank
    of 16 waveforms**, switches instruments live to 4 other waveforms, and then
    demonstrates a software debugger that watches an 8-field motor/PID control
    struct and logs every function that tries to modify it.
  - *Why it needs `smmu`:*
    1. *Automatic Flash caching in SRAM:* All 16 waveforms (512 KB) stay in
       Flash; `smmu` automatically caches only the 4 active voices (128 KB —
       8× larger than the 16 KB XIP cache) in internal SRAM frames and drops
       old clean Flash pages with zero swap writes when you change instruments.
    2. *Unlimited watchpoints:* Cortex-M33 only has **4 hardware DWT
       watchpoints**. Marking a virtual page read-only lets `smmu` watch any
       number of fields at once and report the exact faulting instruction and
       program counter (`PC`) of every stray write.

## 1.2 Why Not Just Put Arrays Directly in PSRAM?

This is the single most important design question on an RP2350B board. Because
the 8 MB PSRAM is directly memory-mapped at `0x11000000` / `0x15000000`, **a
plain, unprotected large array belongs directly in PSRAM (Tier A)**:

- Direct PSRAM XIP cache hit: **16–27 ns**
- Direct PSRAM cache miss / uncached read: **380–568 ns**
- `smmu` Tier C (plain C pointer, emulated): **1,440–2,390 ns** (3–5× slower
  than uncached PSRAM)

So `smmu` is **not** a replacement for direct PSRAM when all you want is one
flat buffer. Instead, `smmu` unlocks capabilities that flat physical PSRAM
cannot provide — especially the three highlighted below:

1. **True address-space isolation at the same virtual address (Key advantage):**
   Physical PSRAM is one flat shared address space: any pointer bug in task A
   can read or corrupt task B, and you cannot link or run two isolated modules
   at the same fixed virtual layout. With `smmu`, each tenant or thread gets
   its own private page table (`smmu_space_t`) — both `edge-A` and `edge-B` in
   App 2 live at `0x60000000` / `0x60601000`, run identical C code, and are
   completely isolated from each other even when pages swap out to PSRAM.
2. **Overcommit — reserving more virtual RAM than physical memory (Key advantage):**
   In direct PSRAM, reserving 12.5 MB fails immediately on an 8 MB chip
   (even including the 520 KB SRAM). With `smmu`, virtual address reservations
   cost **zero** physical SRAM or PSRAM until a page is actually touched — as
   App 2 proves on hardware by reserving **12.5 MB** across two tenants and
   writing across the full 6 MB span of each while using only **356–536 KB**
   of PSRAM swap.
3. **Hardware portability beyond memory-mapped PSRAM (Key advantage):**
   Not every Cortex-M33 board has memory-mapped QSPI/OCTOSPI PSRAM — for
   example, standard STM32H5 boards (WeAct H562, Nucleo H533) have internal
   SRAM and Flash only, or attach bulk storage over SPI / SDIO (SD cards,
   serial PSRAM, flash filesystems) that the CPU cannot dereference directly
   through a C pointer. Because `smmu` talks to backing stores through a tiny
   `read`/`write` backend interface, the exact same application code using
   ordinary C pointers and `smmu_pin()` runs unchanged across RP2350B PSRAM,
   non-memory-mapped SPI RAM, and SD-backed files.
4. **A 160–192 KB SRAM cache instead of the 16 KB shared XIP cache:**
   Direct PSRAM shares a tiny **16 KB** hardware XIP cache with Flash. When an
   active working set is 64–192 KB (such as App 3's 128 KB audio wavetables),
   direct PSRAM thrashes the 16 KB XIP cache (~500 ns/miss), and writes through
   the cached alias drop to **8–10 MB/s** due to write-allocate. With `smmu`
   Tier B (`smmu_pin()`), hot pages stay in **160–192 KB of internal SRAM**
   (16–27 ns native speed) and dirty victims write out through uncached PSRAM
   at **28–32 MB/s**.
5. **Copy-on-Write (CoW) over 16 MB Flash without copying to PSRAM:**
   A 12 MB Flash asset pack cannot even fit inside 8 MB of PSRAM. With `smmu`,
   you can map it read/write as a CoW overlay: untouched pages remain in Flash
   (0 bytes of PSRAM used), only modified pages spill to PSRAM, and unmapping
   instantly restores the factory Flash state.
6. **Fine-grained guard pages and unlimited software watchpoints:**
   The RP2350 has only **8 hardware MPU regions** and **4 DWT watchpoints**.
   `smmu` lets you insert unmapped guard pages between arbitrarily many
   structures and place read-only write watchpoints on dozens of variables at
   once, logging exact faulting VAs and PCs.

# 2. Hardware and Memory Architecture

## 2.1 Physical memory roles

| Memory | Size | Base / Alias | Role in `rp2350-pizero-app` |
|---|---:|---|---|
| Internal SRAM | 520 KB | `0x20000000` | RAM-exec image (~28 KB), relocated vector table (`VTOR`), page tables, 160–192 KB page frame pool, 8 KB filter line ring, 16 KB heap, 24 KB stack |
| External QSPI PSRAM (CS1, GPIO47) | 8 MB | `0x15000000` (uncached) | Swap backing store for dirty anonymous and CoW pages (no wear, ~28–32 MB/s) |
| External QSPI Flash (CS0) | 16 MB | `0x14000000` (uncached) | Boot stub + 836 KB `.asset` pack (`tiles.rgb565`, `waves.q15`, `calib.q16`), read-only with `SMMU_BE_VERIFY` |

Two platform details matter on the Pi-Zero RP2350B:

- **SRAM vector table (`SCB->VTOR`):** `platform_init()` copies the 68-entry
  vector table into a 512-byte-aligned SRAM buffer so `MemManage` and
  `HardFault` entries never fetch vectors from XIP flash.
- **Safe QMI PSRAM timing above 150 MHz:** At 150 MHz, `psram::init()` runs
  the APS6404 PSRAM at `CLKDIV=2` (~75 MHz SCK). At 250 MHz, `CLKDIV=2` would
  clock the PSRAM at 125 MHz (above its reliable window); `platform_init()`
  reprograms `QMI_M1_TIMING` to keep SCK ≤ 75 MHz (`CLKDIV=4` → 62.5 MHz at
  250 MHz) and `MIN_DESELECT >= 50 ns`, then verifies both ends of the 8 MB
  PSRAM through `0x15000000`.

## 2.2 Virtual window layout (8 MB, MPU regions 6 + 7)

```
  App 1 & App 3 (global space, 8 MB window):
  0x60000000  +------------------------------------------+  2 MB
              | App 1: Input RGB565 canvas (1024x1024)   |  ANON RW
  0x60200000  +------------------------------------------+  2 MB
              | App 1: Output RGB565 canvas (1024x1024)  |  ANON RW
  0x60400000  +------------------------------------------+  1 MB
              | App 1 & 3: Flash asset pack (.asset)     |  COPY RO (verified)
  0x60500000  +------------------------------------------+  1 MB
              | App 1 CoW tile overlay / App 3 watchpage |  COPY RW / RO watch
  0x607FFFFF  +------------------------------------------+

  App 2 (two private spaces edge-A & edge-B = 12.5 MB virtual > 8 MB PSRAM):
  0x60000000  +------------------------------------------+  6 MB (per tenant)
              | Tenant sparse time-series arena          |  ANON RW (private)
  0x60600000  +------------------------------------------+  4 KB
              | UNMAPPED GUARD PAGE                      |  traps overruns
  0x60601000  +------------------------------------------+  256 KB (per tenant)
              | Tenant open-addressed KV index           |  ANON RW (private)
  0x607E0000  +------------------------------------------+  64 KB (global)
              | Shared sensor calibration LUT            |  COPY RO (flash)
  0x607FFFFF  +------------------------------------------+
```

## 2.3 SRAM footprint (build sizes)

| Configuration | `.image` | `.bss` (frames + 3 PTE tables + buffers) | `.heap` + `.stack` | Total SRAM | `.asset` (flash) |
|---|---:|---:|---:|---:|---:|
| 4 KB pages (`FRAMES_KB=192`) | 28.2 KiB | 269.6 KiB | 40.0 KiB | **337.8 / 520 KiB** | 836 KiB |
| 1 KB pages (`FRAMES_KB=160`) | 28.2 KiB | 383.6 KiB | 40.0 KiB | **451.8 / 520 KiB** | 836 KiB |

With three address spaces (`global`, `edge-A`, `edge-B`) over an 8 MB window,
each PTE table takes 16 KB at 4 KB pages (48 KB total) versus 64 KB at 1 KB
pages (192 KB total). For 1 KB pages the frame pool defaults to 160 KB (160
frames) to leave ~58 KB of SRAM headroom.

# 3. Application Walkthroughs

## 3.1 App 1: 4 MB RGB565 Tile Compositor & 3×3 Filter (`app-compositor.c`)

- **Stage 1 — Tier B tile-map blit:** Composites a `32 × 32` grid of
  `32 × 32` RGB565 tiles (`1024 × 1024` = 2 MB) from the 256 KB flash tile
  atlas (`tiles.rgb565`) into `APP_WIN_CANVAS_IN` using `smmu_pin()`. Zero
  faults; dirty canvas pages automatically spill to PSRAM swap.
- **Stage 2 — Tier C vector UI overlay:** Draws a border frame, full-canvas
  Bresenham diagonals, and two midpoint circles directly through a plain
  `volatile uint16_t*` pointer into `0x60000000` (7,928 emulated accesses,
  zero MMU calls in the graphics primitives).
- **Stage 3 — Tier B 3×3 RGB565 box filter:** Streams all 1,024 rows of
  `APP_WIN_CANVAS_IN` (2 MB) through a 3-row (6 KB) SRAM sliding line ring
  into `APP_WIN_CANVAS_OUT` (2 MB) using `smmu_pin()`, reading each input page
  once and verifying 64 sampled output pixels against an exact reference
  calculation.
- **Stage 4 — Flash CoW tile patching:** Maps `tiles.rgb565` writable CoW at
  `APP_WIN_SCRATCH`, modifies two tiles in place, forces eviction to PSRAM swap
  by streaming 256 KB of `APP_WIN_CANVAS_OUT`, verifies the edits survived swap
  while the flash read-only view keeps its original CRC-32 (`0xf26b4533`), and
  unmaps ("factory reset").

## 3.2 App 2: Multi-Tenant Isolated Telemetry KV DB (`app-telemetry.c`)

- Creates two private address spaces (`edge-A` and `edge-B`) that both map
  the **exact same virtual ranges**: a **6 MB** sparse time-series arena at
  `0x60000000`, a 4 KB **unmapped guard page** at `0x60600000`, and a 256 KB
  open-addressed KV sensor table (8,192 × 32-byte `kv_slot_t` entries) at
  `0x60601000` — **12.5 MB (`12,800 KB`) combined virtual reservation**,
  larger than the board's entire 8 MB PSRAM + 520 KB SRAM.
- Both tenants share a global read-only 64 KB Q16.16 thermistor calibration LUT
  (`calib.q16`, mapped from flash at `0x607E0000`).
- **Interleaved ingestion & full-span sparse checkpoints:** Runs the **exact
  same C functions** (`tenant_ingest()`, `tenant_lookup()`) for 1,024 samples
  per tenant across 256 sensors while alternating `smmu_activate(&s_space_a)`
  and `smmu_activate(&s_space_b)`, plus writes 16 sparse checkpoints per tenant
  spanning the entire 6 MB arena all the way to its final record at
  `+6 MB - 16 B`. `edge-A` ingests low-band temperatures (< 65.0 °C) and
  `edge-B` high-band (> 65.0 °C).
- **Overcommit beyond 8 MB PSRAM & isolation:** **12,800 KB (12.5 MB)** is
  reserved and actively addressed across both tenants, yet only touched pages
  consume SRAM frames and PSRAM swap slots (**536 KB swap** at 4 KB pages,
  **356 KB swap** at 1 KB pages — a **23×–35×** virtual-to-swap overcommit
  ratio). Every sensor's KV entry and all 32 sparse checkpoints across both
  6 MB arenas are verified intact and isolated after evictions.
- **Guard-page & RO enforcement:** Deliberately writes to `0x60600000`
  (guard page → `SMMU_FAULT_UNMAPPED`) and `0x607E0040` (shared calibration
  LUT → `SMMU_FAULT_PROT`), verifying both are trapped at exact VAs without
  modifying flash data.

*Real-world bug caught during development:* On the first hardware run, `kv_slot_t`
inadvertently placed an 8-byte-aligned `int64_t` at offset 20, making the
struct 40 bytes instead of 32 bytes; `smmu` immediately trapped the resulting
out-of-bounds access at `0x606ce0a8` (`SMMU_FAULT_UNMAPPED`) instead of
silently corrupting SRAM. Adding `_Static_assert(sizeof(kv_slot_t) == 32u)` and
reordering `sum_cal` fixed it cleanly.

### 3.2.1 How a 12.5 MB Virtual Array Is Declared, Constructed, and Used in C

You **never** declare a 12.5 MB C array like `static log_rec_t log[393216];` —
the linker would try to place it in `.bss` (520 KB SRAM) and immediately fail
to link, and even in 8 MB PSRAM two 6 MB + 256 KB arrays (12.5 MB) would not
fit statically. Instead, the arrays in `app-telemetry.c` are **virtual arrays**
built in four steps:

1. **Pick virtual addresses inside the MPU-trapped window (`0x60000000`–`0x607FFFFF`):**
   At boot, `smmu` marks this 8 MB range (where no physical RAM exists on
   RP2350) as *No-Access* in the Cortex-M33 MPU so any load/store traps into
   `smmu`:
   ```c
   #define LOG_VA    0x60000000u   /* start of 6 MB array */
   #define LOG_SIZE  (6u << 20)    /* 6 MB = 393,216 x 16-byte structs */
   #define GUARD_VA  0x60600000u   /* 4 KB left unmapped (catches overflow) */
   #define KV_VA     0x60601000u   /* 256 KB open-addressed hash table */
   ```
   Cost so far: **0 bytes of SRAM and 0 bytes of PSRAM**.

2. **Declare only the small page tables in SRAM (not the 12.5 MB of data):**
   Each tenant owns a page-table array mapping virtual page numbers to physical
   SRAM frames or PSRAM swap slots:
   ```c
   static smmu_space_t s_space_a, s_space_b;
   static smmu_pte_t   s_pte_a[APP_WIN_SIZE >> PAGE_SHIFT];
   static smmu_pte_t   s_pte_b[APP_WIN_SIZE >> PAGE_SHIFT];
   ```
   With 4 KB pages, `s_pte_a` holds `2,048` entries (8 B each = **16 KB**) to
   describe an entire 8 MB address space; with 1 KB pages, `8,192` entries
   (**64 KB**).

3. **Reserve ("construct") the 6.25 MB + 6.25 MB arrays with `smmu_map()` (0 frames allocated):**
   ```c
   smmu_space_init(&s_space_a, s_pte_a, "edge-A");
   smmu_space_init(&s_space_b, s_pte_b, "edge-B");

   for (int i = 0; i < 2; ++i) {
       smmu_map(spaces[i], LOG_VA, LOG_SIZE, SMMU_PROT_RW,
                SMMU_MAP_ANON, NULL, NULL, 0);   /* 6 MB demand-zero array */
       smmu_map(spaces[i], KV_VA,  KV_SIZE,  SMMU_PROT_RW,
                SMMU_MAP_ANON, NULL, NULL, 0);   /* 256 KB hash table */
   }
   ```
   `SMMU_MAP_ANON` marks the PTEs as *"legal to read/write, demand-zero, not
   yet backed by SRAM or PSRAM."* Combined reservation across both tenants is
   `2 × (6,144 + 256) KB = 12,800 KB` (**12.5 MB** — exceeding the 8 MB PSRAM),
   using **0 data frames and 0 PSRAM swap slots** until first touch.

4. **Cast the virtual address to a normal C pointer and index it like any array:**
   ```c
   smmu_activate(&s_space_a);
   log_rec_t *log = (log_rec_t *)LOG_VA;
   log[0].seq      = 1;       /* touches page 0          -> allocates 1 frame */
   log[393215].seq = 0xA00F;  /* touches +6 MB - 16 B    -> allocates 1 frame */

   smmu_activate(&s_space_b);
   ((log_rec_t *)LOG_VA)[393215].seq = 0xB00F; /* separate physical backing */
   ```

**What happens in hardware on `log[393215].seq = 0xA00F`:**
The CPU executes `STR` to `0x605FFFF0`; the MPU raises `MemManage`; `smmu`
checks page `0x5FF` in the active space (`s_space_a`), sees `ANON`, pops one
free SRAM frame (evicting an older dirty page to PSRAM swap if the SRAM frame
pool is full), zeros it, records it in `s_pte_a[0x5FF]`, emulates the store,
and returns. Untouched pages between `log[1024]` and `log[393214]` consume
**0 bytes of SRAM and 0 bytes of PSRAM**.

**Capacity rule:** The virtual index span (`12.5 MB` here) can exceed physical
PSRAM because unwritten pages cost nothing, while the *simultaneously written*
(dirty) pages spill seamlessly from the SRAM frame pool (`160–192 KB`) into the
8 MB PSRAM swap backend (`356–536 KB` used in App 2).

## 3.3 App 3: 48 kHz Wavetable Synth & Software Watchpoints (`app-synth.c`)

- **Part A — 48 kHz 4-voice polyphonic synth:**
  Maps a 512 KB flash bank (`waves.q15`, 16 waveforms × 16,384 Q15 samples =
  32 KB per waveform) read-only via the MMU. Four simultaneous voices playing a
  C-major-7 chord occupy **128 KB** of active wavetables — fitting comfortably
  inside the 160–192 KB SRAM frame pool while the full 512 KB bank stays in
  flash.
  1. Renders 100 ms of 48 kHz mono PCM (4,800 samples) in **Tier C** (cold
     flash demand-paging + 19,200 emulated loads through plain C pointers).
  2. Renders the exact same 100 ms chord in **Tier B** (`smmu_pin()` per voice
     block, zero faults) and verifies **bit-exact PCM identity** with Tier C.
  3. Performs a **live patch switch** to 4 other flash waveforms (`waves 8..11`),
     proving clean flash pages are evicted with **0 swap writes** while still
     beating the 100 ms real-time budget.
- **Part B — Unlimited software write watchpoints:**
  Places a live 8-field `ctrl_block_t` into a virtual page at `APP_WIN_SCRATCH`,
  switches it to `SMMU_PROT_READ`, and installs a watchpoint logger in
  `smmu_segv_hook()`. Reads proceed with zero watchpoint hits, while 5 stray
  writes across 3 functions are trapped with exact `(va, pc, insn, reason)`
  — exceeding the Cortex-M33's 4 hardware DWT comparators — and the watched
  struct stays uncorrupted.

# 4. How to Use `smmu` in Your Own Application

Using `smmu` in a Cortex-M33 application follows four simple steps.

## Step 1 — Initialize the memory pools once at startup

At boot (`main.c`), hand `smmu` three things: a block of internal SRAM for page
frames, a page-table array, and a swap backend (uncached PSRAM at `0x15000000`
on the RP2350B). Then install the two overlapping MPU regions on every core
that will touch the virtual window:

```c
// 1. Backing stores: uncached PSRAM for swap, uncached Flash for read-only assets
smmu_backend_memory_init(&swap_be,  (void*)0x15000000u, 8u << 20, 0);
smmu_backend_memory_init(&flash_be, flash_uncached, pack_size,
                         SMMU_BE_READONLY | SMMU_BE_WEAR_LIMITED | SMMU_BE_VERIFY);

// 2. Configure an 8 MB virtual window at 0x60000000
smmu_config_t cfg = {
    .window_base  = 0x60000000u,
    .window_size  = 8u << 20,
    .page_shift   = 12,            // 12 = 4 KB pages, 10 = 1 KB pages
    .frame_memory = frames,        // e.g. 192 KB buffer in internal SRAM
    .frame_desc   = frame_desc,
    .nframes      = NFRAMES,
    .swap         = &swap_be,
    .swap_bitmap  = swap_bitmap,
    .global_pte   = global_pte,
    .mpu_region   = 6,             // uses MPU regions 6 and 7
};
smmu_init(&cfg);
smmu_mpu_install();                // call once per core
```

## Step 2 — Map virtual address ranges

Pick addresses inside `0x60000000..0x607FFFFF` and declare what backs them:

```c
smmu_space_t* g = smmu_global_space();

// Zero-filled 2 MB RAM buffer (spills to PSRAM swap automatically):
smmu_map(g, 0x60000000u, 2u << 20, SMMU_PROT_RW, SMMU_MAP_ANON, NULL, NULL, 0);

// Read-only view of Flash assets (demand-paged; clean pages are dropped on eviction):
smmu_map(g, 0x60400000u, pack_span, SMMU_PROT_READ, SMMU_MAP_COPY, NULL, &flash_be, 0);

// Writable Copy-on-Write overlay of Flash assets (edits go to PSRAM; Flash untouched):
smmu_map(g, 0x60500000u, tile_span, SMMU_PROT_RW, SMMU_MAP_COPY, NULL, &flash_be, tile_off);
```

Leave an unmapped page (e.g. 4 KB) between two mappings whenever you want a
**guard page** that traps buffer overruns immediately.

## Step 3 — Access virtual memory (Tier C vs Tier B)

Depending on how hot the loop is, access mapped data in one of two ways:

- **Tier C — Plain C pointers (simplest, ~1.4–2.4 µs per access):**
  Cast the virtual address to a normal pointer and read/write directly. Every
  load/store traps and is emulated transparently. Ideal for sparse UI drawing,
  configuration structs, hash tables, or debugging:

  ```c
  volatile uint16_t* fb = (volatile uint16_t*)0x60000000u;
  fb[y * 1024 + x] = 0xF800u;   // works transparently on a 2 MB virtual canvas
  ```

- **Tier B — `smmu_pin()` / `smmu_unpin()` (native SRAM speed, 0 faults):**
  For tight inner loops (audio rendering, image filters, bulk copies, DMA), pin
  a page to get its real physical SRAM pointer, run at full native CPU speed
  (16–27 ns per access, ~20× faster than Tier C), and unpin when finished:

  ```c
  // Bring the page into SRAM, lock it against eviction, and mark dirty (write=1)
  uint16_t* row = (uint16_t*)smmu_pin(g, va, /*write=*/1);
  memcpy(row, pixels, chunk);   // native SRAM speed, zero faults
  smmu_unpin(g, va);            // frame may be evicted again when needed
  ```

## Step 4 — Private address spaces, watchpoints, and cleanup

- **Private address spaces (isolation):** Allocate a `smmu_space_t` and PTE
  table per tenant/task, map private regions at the same virtual addresses, and
  switch between them with `smmu_activate(&tenant_a)` / `smmu_activate(&tenant_b)`.
  Any address not mapped in the active private space falls back to the global
  space (for shared read-only tables or shared data).
- **Software watchpoints:** Mark a mapped page read-only with
  `smmu_protect(g, va, page_size, SMMU_PROT_READ)` and implement
  `smmu_segv_hook(const smmu_fault_info_t* info)` to log `info->va`,
  `info->pc`, and `info->insn[0]`. Return `SMMU_SEGV_SKIP` to block the write
  and keep running, or `SMMU_SEGV_PANIC` to halt immediately.
- **Releasing memory:** Call `smmu_unmap()` (or `smmu_space_destroy()` for a
  private space) to immediately free all SRAM frames and PSRAM swap slots.

## Quick rule of thumb for choosing a tier

| What you are storing | Best tier | Why |
|---|---|---|
| Stacks, ISR data, small hot buffers, DMA rings | **Tier A (normal SRAM/PSRAM)** | Zero overhead; stacks and code cannot live in the `smmu` window |
| Big images, audio banks, large arrays processed in blocks | **Tier B (`smmu_pin()`)** | Larger than SRAM, yet runs inner loops at native SRAM speed |
| Sparse structures, CoW Flash overlays, isolated tasks, watched structs | **Tier C (plain C pointers)** | Transparent C code, instant protection, overcommit, unlimited watchpoints |

# 5. Measured Hardware Results (Pi-Zero RP2350B)

Every configuration below was built from `tests/rp2350-pizero-app/`, flashed
with OpenOCD, and run on the attached Pi-Zero RP2350B board. All four runs
passed **92/92 checks** with **0 flash verify retries** and **0 leaked frames
or swap slots**.

| Metric | 4 KB @ 150 MHz | 1 KB @ 150 MHz | 4 KB @ 250 MHz | **1 KB @ 250 MHz** |
|---|---:|---:|---:|---:|
| PSRAM QMI `CLKDIV` / SCK | `2` (~75 MHz) | `2` (~75 MHz) | `4` (~62 MHz) | `4` (~62 MHz) |
| SRAM frame pool | 192 KB (48 fr) | 160 KB (160 fr) | 192 KB (48 fr) | 160 KB (160 fr) |
| **App 1: Tile blit (2 MB, Tier B)** | 1031 ms (1986 KB/s) | 828 ms (2471 KB/s) | 774 ms (2643 KB/s) | **615 ms (3326 KB/s)** |
| **App 1: Vector UI (Tier C, 7928 faults)** | 696 ms | **431 ms** | 736 ms | 442 ms |
| **App 1: 3×3 filter (2→2 MB, Tier B)** | 1505 ms (696 Kpx/s) | 1508 ms (695 Kpx/s) | **976 ms (1074 Kpx/s)** | 977 ms (1072 Kpx/s) |
| **App 1: CoW tile patch + flash CRC** | PASS (14 swapped) | PASS (54 swapped) | PASS (14 swapped) | PASS (54 swapped) |
| **App 2: Multi-tenant ingest (2×1024 + 6 MB sparse)** | 564 ms (275 µs/rec) | 268 ms (131 µs/rec) | 528 ms (257 µs/rec) | **214 ms (104 µs/rec)** |
| **App 2: Swap used / 12.5 MB reserved (> 8 MB PSRAM)** | 536 KB (134 slots) | **356 KB (356 slots)** | 536 KB (134 slots) | **356 KB (356 slots)** |
| **App 3: Synth Tier C (100 ms @ 48 kHz)** | 139.6 ms (139.6% RT) | 139.7 ms (139.7% RT) | **89.1 ms (89.1% RT)** | 89.2 ms (89.2% RT) |
| **App 3: Synth Tier B (`smmu_pin`)** | 6.8 ms (6.8% RT) | 15.4 ms (15.4% RT) | **4.1 ms (4.1% RT)** | 9.3 ms (9.3% RT) |
| **App 3: Synth patch switch (4 new waves)** | 36.5 ms (0 swap wr) | 45.2 ms (0 swap wr) | **27.1 ms (0 swap wr)** | 32.4 ms (0 swap wr) |
| **App 3: Software watchpoints (5 writes)** | 5/5 PASS | 5/5 PASS | 5/5 PASS | 5/5 PASS |
| **Full suite wall time / checks** | 4322 ms (92/92) | 3568 ms (92/92) | 3405 ms (92/92) | **2635 ms (92/92)** |

# 6. Engineering Takeaways

1. **Hybrid Tier B + Tier C makes large-memory embedded apps practical.**
   - In App 1, moving a `1024 × 1024` 3×3 filter to Tier B (`smmu_pin()` + a
     6 KB line ring) delivers **> 1.07 megapixels/s** across a 4 MB virtual
     working set on a 520 KB microcontroller, while sparse UI vector drawing
     uses ordinary C pointers (Tier C) with zero MMU boilerplate.
   - In App 3, switching the 48 kHz inner loop from Tier C to Tier B drops CPU
     load from **89.1% → 4.1% RT** at 250 MHz (**21.7× speedup**) and
     **139.6% → 6.8% RT** at 150 MHz (**20.5× speedup**), while keeping the
     full 512 KB wavetable bank in flash.
2. **Working-set sizing matters more than clock speed.**
   During App 3 bring-up, 4 × 64 KB wavetables (256 KB active) exceeded the
   192 KB frame pool and thrashed flash (1,867 page-ins, ~1.48 s per 100 ms of
   audio). Sizing each waveform to 32 KB (16 waveforms in 512 KB flash, 128 KB
   active for 4 voices) eliminated thrashing and dropped rendering to **4.1 ms**
   at 250 MHz (**6.8 ms** at 150 MHz).
3. **1 KB vs 4 KB pages on real workloads:**
   - **1 KB pages** cut total suite time by **23%** (2.64 s vs 3.41 s at
     250 MHz) and cut sparse multi-tenant DB ingest time by **2.5×** (214 ms vs
     528 ms) while using **34% less PSRAM swap** (356 KB vs 536 KB out of
     12.5 MB reserved).
   - **4 KB pages** win for tight-loop pinned streaming over resident data
     (App 3 Tier B synth: **4.1 ms** vs 9.3 ms, because `smmu_pin()` is called
     4× less often) and use **4× less page-table SRAM** (48 KB vs 192 KB for
     three 8 MB address spaces).
4. **150 MHz vs 250 MHz:**
   - **150 MHz @ 1.10 V** is the official in-spec choice: App 3 Tier B runs at
     only **6.8% RT** (and live patch switching at 36.5% RT), with ~2.15× lower
     core power and faster 75 MHz PSRAM (`CLKDIV=2`).
   - **250 MHz @ 1.25 V** (experimental overclock) boosts CPU-heavy Tier B
     filtering (`696 → 1074 Kpx/s`, +54%) and makes even pure Tier C 48 kHz
     4-voice synthesis beat real time (**89.1% RT**).

# 7. Build Configuration and Run

Every configuration builds into its own `build-p$(PAGE_SHIFT)-$(SYS_KHZ)/`
directory, so all combinations of clock frequency and page size coexist without
`make clean`.

| Variable | Default | Allowed Values & Effect |
| --- | :---: | --- |
| `SYS_KHZ` | `150000` | `150000` (150 MHz @ 1.10 V, official spec, PSRAM `CLKDIV=2` ~75 MHz), `250000` (250 MHz @ 1.25 V, experimental overclock, PSRAM `CLKDIV=4` ~62 MHz), `200000` (1.20 V), `120000`, `100000`, `48000` (1.10 V). |
| `PAGE_SHIFT` | `12` | `12` (4 KB pages, 48 frames default) or `10` (1 KB pages, 160 frames default). |
| `FRAMES_KB` | `192` (`p12`) / `160` (`p10`) | Physical SRAM page-frame pool size in KB (must stay within 520 KB SRAM alongside PTEs, `.image`, heap & stack). |
| `EXTRA_DEFS` | *(empty)* | Extra compiler `-D` flags (e.g., `-DPICO2_UART_TX_PIN=12 -DPICO2_UART_RX_PIN=13`). |
| `CROSS` | `arm-none-eabi-` | Toolchain prefix (or prepend toolchain `bin/` to `PATH`). |
| `UOS_TESTS` / `UOS_BUILD` | *(repo path)* | Paths to µOS++ `cortexm-pico2` board sources and RP2350 CMSIS device headers. |
| `TIMEOUT` / `OPENOCD` | `600` | `./run.sh` environment overrides for OpenOCD binary and timeout (seconds). |

```sh
cd tests/rp2350-pizero-app

# Official 150 MHz builds (4 KB and 1 KB pages)
make
./run.sh                                     # build-p12-150000/smmu-app.elf

make PAGE_SHIFT=10
./run.sh build-p10-150000/smmu-app.elf

# Experimental 250 MHz overclock builds (PSRAM auto-scaled to CLKDIV=4)
make SYS_KHZ=250000
./run.sh build-p12-250000/smmu-app.elf

make PAGE_SHIFT=10 SYS_KHZ=250000
./run.sh build-p10-250000/smmu-app.elf

# Custom example (200 MHz, 4 KB pages, 160 KB SRAM frame pool):
make SYS_KHZ=200000 PAGE_SHIFT=12 FRAMES_KB=160
```

**Companion documentation:**

- `docs/SOFTWARE-MMU.md` — Core `smmu` architecture, instruction emulator, and micro-benchmarks.
- `docs/PICO2-STANDARD-APP.md` — No-PSRAM (`swap = NULL`) real-application suite on a stock Raspberry Pi Pico 2 (`tests/rp2350-pico2-app/`).
- `docs/RP2350-PIZERO-SDSWAP.md` — Up to **1 GB microSD swap** & persistent disk-backed `mmap` on Pi-Zero RP2350B (`tests/rp2350-pizero-sdswap/`).
- `docs/TLB-SMMU.md` — Standalone `libtlb_smmu.a` (256 MB 2-level page tables, ASID Soft-TLB, POSIX SHM), `RP2350-UnixLite`, heterogeneous ARM Cortex-M33 + Hazard3 RISC-V mode, and the ARM / RISC-V root choice (`tlb_smmu/`).
