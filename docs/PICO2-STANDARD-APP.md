---
title: "Real-Application Software MMU Suite on the Standard Raspberry Pi Pico 2"
subtitle: "Running smmu with no PSRAM (swap = NULL): design, memory layout, and measured RP2350A results"
date: "14 December 2026"
---

# 1. Overview

`tests/rp2350-pico2-app/` is the **no-PSRAM** counterpart to
`tests/rp2350-pizero-app/`, targeting a stock **Raspberry Pi Pico 2**
(RP2350A, dual Cortex-M33, **520 KB SRAM**, **4 MB QSPI flash**, **no external
PSRAM**).

A common question about software virtual memory on microcontrollers is whether
`smmu` still works — and is still useful — when a board has **no PSRAM at all**
(`cfg.swap = NULL`). This suite proves on real Pico 2 hardware that it does,
and demonstrates the full set of virtual-memory capabilities that require only
internal SRAM and on-board QSPI flash:

1. **App 1 — 1 MB Flash Sprite Atlas, 3×3 Filter & No-Swap Copy-on-Write**
   Streams a `1 MB` read-only RGB565 sprite atlas (`512` tiles of `32 × 32`)
   from QSPI flash through a `176–224 KB` SRAM frame pool (4.5–5.8× smaller
   than the atlas), runs a 3×3 spatial filter via `smmu_pin()` (Tier B),
   performs 4,000 random sprite pixel lookups via ordinary C pointers (Tier C),
   and patches 8 tiles (`16 KB` dirty) via Copy-on-Write — then streams the
   entire `1 MB` atlas past those dirty pages to prove that `smmu`'s clock
   evictor **skips dirty frames when `swap = NULL`** and recycles only clean
   flash-backed frames with zero swap writes.
2. **App 2 — Multi-Tenant Isolated Telemetry KV Database (12.1 MB Overcommit, No PSRAM)**
   Creates two private address spaces (`edge-A` and `edge-B`) at **identical
   virtual addresses** (`0x60000000` 6 MB sparse time-series log, `0x60600000`
   4 KB unmapped guard page, `0x60601000` 64 KB open-addressed KV sensor index
   = **12.125 MB / 12,416 KB reserved** with **0 bytes of PSRAM**), sharing a
   read-only 64 KB flash calibration LUT at `0x607E0000`. Because pages are
   allocated strictly on demand, the entire 12.1 MB reservation runs in only
   **80 KB SRAM** (1 KB pages) or **180 KB SRAM** (4 KB pages).
3. **App 3 — 48 kHz Polyphonic Flash-Wavetable Synth & Software Watchpoints**
   Renders 4 simultaneous voices at 48 kHz from a `512 KB` QSPI flash wavetable
   bank (`16 × 32 KB` Q15 waveforms, `128 KB` active in SRAM frames) in both
   Tier C (transparent C pointers) and Tier B (`smmu_pin()`), performs a live
   patch switch to 4 new flash waveforms, and traps 5 independent stray writes
   using unlimited software write watchpoints (exceeding the Cortex-M33's 4
   hardware DWT comparators).

In addition, `main.c` explicitly verifies at startup that passing the read-only
flash backend as `cfg.swap` is rejected with `SMMU_E_INVAL`, confirming that
`smmu` refuses to wear out or corrupt QSPI flash as swap storage.

All four hardware builds (**4 KB / 1 KB pages × 150 MHz / 250 MHz**) pass
**84/84 checks** on a standard Pico 2 (attached via a Raspberry Pi Debug Probe
over SWD) with **0 swap writes** and **0 leaked frames**.

## 1.1 In Plain English: What This Proves on a Stock $5 Pico 2

Without external PSRAM, a standard Pico 2 has only **520 KB of SRAM** and
**4 MB of QSPI Flash**. Normally, developers assume virtual memory needs a
multi-megabyte swap device to do anything interesting. In practice, **most of
the high-value features of `smmu` do not need swap at all**:

- **Demand paging large read-only Flash assets (App 1 & App 3):** You can map
  megabytes of sprites, fonts, audio wavetables, lookup tables, or ML weights
  directly from QSPI Flash into a virtual window (`0x60000000`). `smmu` loads
  only the pages you actually touch into a large `176–224 KB` internal SRAM
  cache (11–14× larger than the RP2350's 16 KB XIP cache) and silently discards
  clean pages when frames are needed elsewhere.
- **No-swap Copy-on-Write overlays (App 1):** You can overlay a `1 MB` Flash
  asset with `smmu_map(..., SMMU_PROT_RW, SMMU_MAP_COPY, ...)` and modify a
  handful of tiles (say `16 KB` across 8 tiles) in place. Because
  `cfg.swap == NULL`, `smmu`'s clock replacement algorithm knows dirty frames
  cannot be evicted, keeps them resident in SRAM, and evicts only clean Flash
  frames as other data streams through. Unmapping releases the CoW overlay
  without touching Flash.
- **True multi-tenant address isolation (App 2):** Two tenants (`edge-A` and
  `edge-B`) run the exact same C functions against the exact same virtual
  addresses (`0x60000000`, `0x60601000`), backed by separate SRAM frames.
  Neither tenant can read or corrupt the other's memory, and an unmapped guard
  page at `0x60600000` catches buffer overflows deterministically.
- **Massive virtual overcommit without PSRAM (App 2):** Reserving `6 MB` per
  tenant (`12.1 MB` total across two tenants) on a 520 KB chip costs zero SRAM
  up front. Only the pages actually written (`80 KB` at 1 KB pages, `180 KB` at
  4 KB pages) consume physical frames — a **155× overcommit ratio** at 1 KB
  pages!
- **Unlimited software write watchpoints (App 3):** Any page can be flipped to
  read-only with `smmu_protect()` to catch stray writes on arbitrary structs or
  fields, far beyond the CPU's 4 hardware DWT watchpoint registers.
- **Hardware portability:** The exact same `smmu` application code runs
  unchanged on a stock 4 MB Pico 2 (`swap = NULL`), a Pi-Zero RP2350B with
  8 MB PSRAM (`swap = psram`), or a board with SPI PSRAM / SD-card swap — only
  the backend plugged into `smmu_init()` changes.

## 1.2 What Changes Without PSRAM (`swap = NULL`)

Every dirty (writable, modified) page has nowhere to spill when `cfg.swap` is
`NULL`. This establishes one simple, hard rule:

> **Rule of thumb for `swap = NULL`:** Clean read-only data (Flash) can be
> arbitrarily larger than SRAM (up to the full 4 MB QSPI Flash), and virtual
> address reservations can be arbitrarily sparse (tens of megabytes), **as long
> as the simultaneously live *dirty* pages fit inside the SRAM frame pool**
> (`176–224 KB` here), leaving at least a few frames free for clean Flash
> streaming.

If a workload creates more dirty data than SRAM frames (for example, the 4 MB
writable RGB565 framebuffers in `tests/rp2350-pizero-app`), `smmu` returns
`SMMU_E_NOMEM` cleanly instead of corrupting memory. Adding an external SPI
PSRAM chip, QSPI PSRAM (as on Pi-Zero), or a Flash/SD block-device backend
immediately lifts that dirty-page limit without changing application code.

# 2. Platform & Memory Layout

## 2.1 Standard Pico 2 vs Pi-Zero RP2350B

| Property | Standard Pico 2 (`rp2350-pico2-app`) | Pi-Zero RP2350B (`rp2350-pizero-app`) |
| --- | --- | --- |
| MCU | RP2350A (dual Cortex-M33, 30 GPIO) | RP2350B (dual Cortex-M33, 48 GPIO) |
| Internal SRAM | 520 KB | 520 KB |
| QSPI Flash (CS0) | 4 MB (`0x10000000` / `0x14000000`) | 16 MB (`0x10000000` / `0x14000000`) |
| External PSRAM (CS1) | **None** (`cfg.swap = NULL`) | 8 MB QSPI (`0x15000000` uncached) |
| Flash verify flag | Not needed (single-pass read) | `SMMU_BE_VERIFY` (double-read) |
| Flash M0 clock | `CLKDIV=3` (~50 MHz @ 150) / `CLKDIV=5` (~50 MHz @ 250) | `CLKDIV=3` (~50 MHz @ 150) / `CLKDIV=5` (~50 MHz @ 250) |
| Debug probe | Raspberry Pi Debug Probe (`2e8a:000c`, SWD 1 MHz) | XV-Link (`0416:5951`, SWD 2 MHz) |
| Status LED | GPIO25 (active high) | GPIO5 (active high) |
| SRAM frame pool | **224 KB** (4 KB) / **176 KB** (1 KB) | 192 KB (4 KB) / 160 KB (1 KB) |
| Flash asset pack | 1,604 KB (~1.57 MB) | 836 KB |

Notice two interesting advantages of the standard Pico 2 in this configuration:

1. **Larger SRAM frame pool (`+32 KB` at 4 KB pages, `+16 KB` at 1 KB pages):**
   With `cfg.swap = NULL`, there is no swap-slot tracking bitmap and no PSRAM
   driver code or buffers in SRAM, freeing 32 KB more SRAM for physical frames
   (`56 × 4 KB = 224 KB` vs `48 × 4 KB = 192 KB` on Pi-Zero).
2. **Faster QSPI Flash page-ins (no `SMMU_BE_VERIFY`):** The stock Pico 2's
   4 MB QSPI Flash (Winbond W25Q32) reads cleanly over the uncached XIP alias
   (`0x14xxxxxx`) in a single pass without needing the double-read verification
   (`SMMU_BE_VERIFY`) that was used on the Pi-Zero's 16 MB Flash. This cuts
   Flash page-in cost roughly in half.

## 2.2 Static SRAM Footprint

Both page-size configurations execute code out of SRAM (`PICO2_RAM_EXEC=1` via
`pico2-ram.ld`), leaving `.asset` (`1,604 KB`) in QSPI Flash:

| Build (`PAGE_SHIFT`) | `.image` (code+rodata+data) | `.bss` (frames + `smmu` state) | `.heap` + `.stack` | Total SRAM used / 520 KiB | Free SRAM margin |
| --- | ---: | ---: | ---: | ---: | ---: |
| `PAGE_SHIFT=12` (4 KB, 56 frames = 224 KB) | 25.3 KiB | 297.4 KiB | 40.0 KiB | **362.7 KiB** (69.8%) | 157.3 KiB |
| `PAGE_SHIFT=10` (1 KB, 176 frames = 176 KB) | 25.3 KiB | 394.8 KiB | 40.0 KiB | **460.1 KiB** (88.5%) | 59.9 KiB |

At `1 KB` pages, the 8 MB virtual window has `8,192` virtual pages instead of
`2,048`, so page tables and per-page metadata take ~148 KB more `.bss` than at
`4 KB` pages; accordingly, `Makefile` sizes the frame pool to `176 KB`
(`176 × 1 KB`) so total static SRAM stays comfortably under 520 KB with
~50 KB headroom.

## 2.3 Virtual Address Window (`0x60000000`, 8 MB)

```
0x60000000  +-----------------------------------------------------------+
            | App 1: 1 MB Flash Sprite Atlas (512 x 32x32 RGB565)       |
            |   - Pass 1 & 2: RO Flash demand-paged (Tier B + Tier C)   |
            |   - Pass 3: RW + CoW overlay (16 KB dirty survives 1 MB   |
            |             clean eviction stream, 0 swap)                |
            |                                                           |
            | App 2: Multi-Tenant Telemetry DB (2 private spaces)       |
            |   0x60000000 .. 0x605FFFFF : 6 MB sparse log per tenant   |
            |   0x60600000 .. 0x60600FFF : 4 KB UNMAPPED guard page     |
            |   0x60601000 .. 0x60610FFF : 64 KB open-addressed KV      |
            |   0x607E0000 .. 0x607EFFFF : 64 KB shared RO Flash calib  |
            |   (2 x 6,208 KB = 12,416 KB / 12.1 MB virtual reserved)   |
            |                                                           |
            | App 3: 48 kHz Polyphonic Wavetable Synth + Watchpoints    |
            |   0x60000000 .. 0x60190FFF : 1,604 KB Flash pack RO       |
            |     (0x60101000 .. 0x60180FFF : 512 KB waves.q15)         |
            |   0x60200000 .. 0x60200FFF : watched ctrl_block_t page    |
0x607FFFFF  +-----------------------------------------------------------+
```

## 2.4 Flash Asset Pack (`mkpico2pack.py`, 1,604 KB)

`mkpico2pack.py` generates a deterministic `1,604 KB` binary pack embedded in
the `.asset` Flash section (`0x10007000`..`0x10198000`, using ~40% of the
Pico 2's 4 MB Flash):

| Asset | Size | Contents | CRC32 |
| --- | ---: | --- | --- |
| `atlas.rgb565` | 1,024 KB | 512 sprite tiles (`32 × 32` RGB565, 2 KB/tile) | `0x27486d0f` |
| `waves.q15` | 512 KB | 16 Q15 waveforms (`16,384` samples × 2 B = 32 KB each) | `0x726c25ad` |
| `calib.q16` | 64 KB | `16,384` Q16.16 sensor calibration entries | `0x604e7171` |
| Header + pad | 4 KB | Magic, offsets, lengths, CRCs (`SMMUP2A1`) | verified at boot |

# 3. Application Walkthroughs

## 3.1 App 1 — 1 MB Flash Sprite Atlas, 3×3 Filter & No-Swap CoW (`app-atlas.c`)

App 1 exercises three distinct access patterns over a `1 MB` Flash image that is
`4.5–5.8×` larger than the SRAM frame pool:

1. **Tier B streaming 3×3 filter (`512` tiles):** Iterates across all 512 tiles
   using `smmu_pin()` to get direct SRAM pointers to each tile's pages (zero
   per-pixel faults), computes a 3×3 weighted RGB565 spatial filter over all
   `524,288` pixels, and verifies a deterministic checksum. Every page of the
   1 MB atlas faults in once (`256` page-ins at 4 KB, `1,024` at 1 KB) and
   cleanly evicts older atlas pages (`201` / `849` evictions, `0` swap).
2. **Tier C random sprite lookups (`4,000` operations):** Reads 4,000
   pseudo-random pixels across all 512 tiles through an ordinary C pointer
   (`const uint16_t *atlas = (const uint16_t *)0x60000000`). Because the working
   set is `1 MB` and SRAM frames hold `176–224 KB`, ~65–77% of random accesses
   miss and demand-page from QSPI Flash on the fly.
3. **No-swap Copy-on-Write dirty retention:** Maps a `1 MB` CoW view of the
   atlas at `0x60200000` (`smmu_map(..., SMMU_PROT_RW, SMMU_MAP_COPY, ...)`),
   patches 8 spread-out tiles (`tid = t * 60 + 5`, `16 KB` of modified pixels
   touching `8` distinct 4 KB frames = `32 KB`, or `16` × 1 KB frames), and
   then reads every page of the original `1 MB` read-only Flash atlas at
   `0x60001000` to force a full `1 MB` eviction wave (`253` clean evictions at
   4 KB, `1,022` at 1 KB). After the wave finishes, App 1 reads back all 8
   patched tiles and verifies that **every modified pixel survived intact in
   SRAM with 0 swap writes**, while the read-only Flash view still holds the
   original factory pixels, then unmaps the CoW overlay cleanly.

## 3.2 App 2 — Multi-Tenant Isolated Telemetry KV DB (`app-telemetry.c`)

App 2 runs two completely isolated sensor tenants (`edge-A` and `edge-B`) on a
no-PSRAM Pico 2:

- Each tenant maps:
  - `0x60000000`..`0x605FFFFF` (**6 MB** anonymous sparse time-series arena),
  - `0x60600000`..`0x60600FFF` (**4 KB unmapped guard page**),
  - `0x60601000`..`0x60610FFF` (**64 KB** open-addressed KV table of `2,048`
    32-byte slots, `kv_slot_t`),
  - `0x607E0000`..`0x607EFFFF` (**64 KB** shared read-only Flash calibration
    LUT).
- Combined virtual reservation across both tenants is
  `2 × (6,144 + 64) KB = 12,416 KB` (**12.125 MB** — **23.9× total Pico 2
  SRAM**, with **0 bytes of PSRAM**).
- Both tenants interleave `512` sensor records each (`1,024` total) plus `8`
  sparse checkpoint records placed across the full `6 MB` span (up to offset
  `6 MB - 16 B`).
- `edge-A` ingests cool readings (`< 65.0 °C`) and `edge-B` ingests hot
  readings (`> 65.0 °C`) at the **exact same virtual addresses**. Verification
  switches between spaces and confirms zero cross-tenant leakage, exact
  per-sensor record counts and temperature bounds (`min`/`max`), exact sparse
  checkpoint recall at the 6 MB boundary, and deterministic fault trapping when
  writing to either the guard page (`0x60600000`) or the shared read-only
  calibration table (`0x607E0000`).

### 3.2.1 How a 12 MB Virtual Array Is Declared, Constructed, and Used in C

You **never** declare a 12 MB C array like `static log_rec_t log[393216];` —
the linker would try to place it in `.bss` (520 KB SRAM) and immediately fail
to link. Instead, the 12.1 MB arrays in `app-telemetry.c` are **virtual
arrays** built in four steps:

1. **Pick virtual addresses inside the MPU-trapped window (`0x60000000`–`0x607FFFFF`):**
   At boot, `smmu` marks this 8 MB range (where no physical RAM exists on
   RP2350) as *No-Access* in the Cortex-M33 MPU so any load/store traps into
   `smmu`:
   ```c
   #define LOG_VA    0x60000000u   /* start of 6 MB array */
   #define LOG_SIZE  (6u << 20)    /* 6 MB = 393,216 x 16-byte structs */
   #define GUARD_VA  0x60600000u   /* 4 KB left unmapped (catches overflow) */
   #define KV_VA     0x60601000u   /* 64 KB open-addressed hash table */
   ```
   Cost so far: **0 bytes of SRAM**.

2. **Declare only the small page tables in SRAM (not the 12 MB of data):**
   Each tenant owns a page-table array mapping virtual page numbers to physical
   SRAM frames:
   ```c
   static smmu_space_t s_space_a, s_space_b;
   static smmu_pte_t   s_pte_a[APP_WIN_SIZE >> PAGE_SHIFT];
   static smmu_pte_t   s_pte_b[APP_WIN_SIZE >> PAGE_SHIFT];
   ```
   With 4 KB pages, `s_pte_a` holds `2,048` entries (8 B each = **16 KB**) to
   describe an entire 8 MB address space; with 1 KB pages, `8,192` entries
   (**64 KB**).

3. **Reserve ("construct") the 6 MB + 6 MB arrays with `smmu_map()` (0 frames allocated):**
   ```c
   smmu_space_init(&s_space_a, s_pte_a, "edge-A");
   smmu_space_init(&s_space_b, s_pte_b, "edge-B");

   for (int i = 0; i < 2; ++i) {
       smmu_map(spaces[i], LOG_VA, LOG_SIZE, SMMU_PROT_RW,
                SMMU_MAP_ANON, NULL, NULL, 0);   /* 6 MB demand-zero array */
       smmu_map(spaces[i], KV_VA,  KV_SIZE,  SMMU_PROT_RW,
                SMMU_MAP_ANON, NULL, NULL, 0);   /* 64 KB hash table */
   }
   ```
   `SMMU_MAP_ANON` marks the PTEs as *"legal to read/write, demand-zero, not
   yet backed by SRAM."* Combined reservation across both tenants is
   `2 × (6,144 + 64) KB = 12,416 KB` (**12.1 MB**), using **0 data frames**
   until first touch.

4. **Cast the virtual address to a normal C pointer and index it like any array:**
   ```c
   smmu_activate(&s_space_a);
   log_rec_t *log = (log_rec_t *)LOG_VA;
   log[0].seq      = 1;       /* touches page 0          -> allocates 1 frame */
   log[393215].seq = 0xA007;  /* touches +6 MB - 16 B    -> allocates 1 frame */

   smmu_activate(&s_space_b);
   ((log_rec_t *)LOG_VA)[393215].seq = 0xB007; /* separate physical SRAM frame */
   ```

**What happens in hardware on `log[393215].seq = 0xA007`:**
The CPU executes `STR` to `0x605FFFF0`; the MPU raises `MemManage`; `smmu`
checks page `0x5FF` in the active space (`s_space_a`), sees `ANON`, pops one
free SRAM frame (`1 KB` or `4 KB`), zeros it, records it in `s_pte_a[0x5FF]`,
emulates the store, and returns. Untouched pages between `log[512]` and
`log[393214]` consume **0 bytes of SRAM**.

**Capacity rule:** The virtual index span (`12.1 MB` here) is limited only by
the virtual window size and number of spaces, while the *simultaneously
written* (dirty) pages must fit in the SRAM frame pool (`176–224 KB` on stock
Pico 2 with `swap = NULL`; `80 KB` used at 1 KB pages, `180 KB` at 4 KB pages).
Adding PSRAM swap (as on Pi-Zero) extends the live dirty capacity to the size
of PSRAM without changing any of the C code above.

## 3.3 App 3 — 48 kHz Wavetable Synth & Software Watchpoints (`app-synth.c`)

App 3 renders `100 ms` of mono 48 kHz audio (`4,800` output samples) across
`4` simultaneous detuned voices from the `512 KB` Flash wavetable bank
(`16 × 32 KB` waveforms, `128 KB` active working set):

1. **Tier C (`cold + emulated`):** Transparent C pointer reads
   (`waves[v][idx]`) trigger `19,200` MemManage faults (4 voices × 4,800
   samples) plus cold Flash page-ins (`32` at 4 KB, `128` at 1 KB).
2. **Tier B (`smmu_pin`):** Pins the active wavetable pages in SRAM and renders
   the exact same `4,800` samples with **0 faults**, verifying **bit-exact
   equality** against the Tier C buffer.
3. **Live patch switch:** Switches all 4 voices to 4 different waveforms in the
   `512 KB` Flash bank, faulting in `128 KB` of new waveforms (`32` / `128`
   page-ins, `9` / `81` clean evictions, `0` swap) while staying well below the
   100 ms real-time budget.
4. **Unlimited software write watchpoints:** Maps a control-block page
   (`ctrl_block_t`, 1 page at `0x60200000`), flips it read-only with
   `smmu_protect()`, triggers 5 deliberate stray writes at distinct field
   offsets (`0, 4, 12, 16, 24`, exceeding the Cortex-M33's 4 hardware DWT
   comparators), verifies all 5 are trapped with exact faulting VA and caller
   PC while leaving every protected field untouched, and then unmaps the page
   cleanly.

# 4. Measured Hardware Results (Standard Pico 2)

All measurements were collected on a stock **Raspberry Pi Pico 2 (RP2350A rev 2,
4 MB QSPI Flash, 520 KB SRAM, NO PSRAM)** via SWD semihosting using the
Cortex-M33 DWT cycle counter (`CYCCNT`). Every configuration passed **84/84
checks** with **0 failures**, **0 swap writes**, and **all frames returned free
at exit**.

## 4.1 Complete 4-Way Matrix (Page Size × CPU Clock)

| Metric | 4 KB @ 150 MHz | 1 KB @ 150 MHz | 4 KB @ 250 MHz | 1 KB @ 250 MHz |
| --- | ---: | ---: | ---: | ---: |
| SRAM frame pool | 224 KB (56) | 176 KB (176) | 224 KB (56) | 176 KB (176) |
| Flash M0 clock | ~50 MHz (`DIV=3`) | ~50 MHz (`DIV=3`) | ~50 MHz (`DIV=5`) | ~50 MHz (`DIV=5`) |
| **App 1: 1 MB atlas 3×3 filter (Tier B)** | 662 ms (790 Kpx/s) | 665 ms (788 Kpx/s) | **413 ms (1,267 Kpx/s)** | 415 ms (1,263 Kpx/s) |
| **App 1: 4,000 random 1 MB lookups (Tier C)** | 650 ms (162 µs/op) | 159 ms (39 µs/op) | 582 ms (145 µs/op) | **136 ms (34 µs/op)** |
| **App 1: CoW 16 KB dirty / 1 MB clean evict** | PASS (253 evict, 0 swap) | PASS (1,022 evict, 0 swap) | PASS (253 evict, 0 swap) | PASS (1,022 evict, 0 swap) |
| **App 2: Interleaved ingest (1,024 recs + sparse)** | 57 ms (56 µs/rec) | 53 ms (51 µs/rec) | 35 ms (34 µs/rec) | **32 ms (31 µs/rec)** |
| **App 2: 12.1 MB overcommit SRAM used** | 180 KB (45 frames) | **80 KB (80 frames)** | 180 KB (45 frames) | **80 KB (80 frames)** |
| **App 2: Overcommit ratio (virtual / SRAM)** | 69.0× | **155.2×** | 69.0× | **155.2×** |
| **App 3: Synth Tier C (100 ms @ 48 kHz)** | 116.1 ms (116.1% RT) | 116.5 ms (116.5% RT) | **71.6 ms (71.6% RT)** | 71.9 ms (71.9% RT) |
| **App 3: Synth Tier B (`smmu_pin`, 100 ms)** | 6.8 ms (6.8% RT) | 15.4 ms (15.4% RT) | **4.1 ms (4.1% RT)** | 9.2 ms (9.2% RT) |
| **App 3: Synth patch switch (4 new Flash waves)** | 13.3 ms (32 ins) | 22.0 ms (128 ins) | **10.0 ms (32 ins)** | 15.2 ms (128 ins) |
| **App 3: Software watchpoints (5/5 trapped)** | PASS | PASS | PASS | PASS |
| **Total suite wall time** | 2,126 ms | 1,664 ms | 1,532 ms | **1,103 ms** |
| **Swap writes / checks passed** | 0 / 84 PASS | 0 / 84 PASS | 0 / 84 PASS | 0 / 84 PASS |

## 4.2 Standard Pico 2 vs Pi-Zero RP2350B (Shared Workloads at 250 MHz)

Where the two suites run identical workloads (App 3 synth at 48 kHz over the
same `512 KB` Flash wavetable bank), the standard Pico 2 is **equal or faster**
than the Pi-Zero RP2350B:

| Workload (250 MHz) | Standard Pico 2 (4 KB, no PSRAM) | Pi-Zero RP2350B (4 KB, 8 MB PSRAM) | Why |
| --- | ---: | ---: | --- |
| Synth Tier C (100 ms, cold + 19,200 faults) | **71.6 ms** (71.6% RT) | 89.1 ms (89.1% RT) | Single-pass Flash read vs `SMMU_BE_VERIFY` double-read |
| Synth Tier B (`smmu_pin`, 100 ms) | **4.1 ms** (4.1% RT) | **4.1 ms** (4.1% RT) | Pure SRAM DSP (0 faults) — identical CPU speed |
| Synth patch switch (4 new Flash waves) | **10.0 ms** | 27.1 ms | Single-pass Flash read + 224 KB frame pool (only 9 evictions) |
| App 2 overcommit (12+ MB reserved, 0 swap vs PSRAM) | **12.1 MB** in 80–180 KB SRAM | **12.5 MB** in SRAM + 356–536 KB PSRAM | Pico 2 fits dirty set in SRAM; Pi-Zero spills larger sets to PSRAM |

# 5. Engineering Takeaways

1. **Page size matters even more without PSRAM (`1 KB` vs `4 KB`):**
   - For **sparse/overcommitted writable data** (App 2), `1 KB` pages cut
     physical SRAM consumption by **2.25×** (`80 KB` vs `180 KB` for the exact
     same 12.1 MB virtual layout) because each sparse checkpoint or touched
     hash bucket allocates `1 KB` instead of `4 KB`. When dirty pages cannot
     swap out, `1 KB` pages more than double how many distinct sparse regions
     fit in SRAM.
   - For **random Flash reads** (App 1 pass 2), `1 KB` pages are **4.3×
     faster** (`34 µs/op` vs `145 µs/op` at 250 MHz) because each cache miss
     transfers `1 KB` instead of `4 KB` over QSPI Flash (~50 MHz), and the
     176-frame pool holds 3.1× more distinct sprite localities than the 56-frame
     pool (`2,623` misses vs `3,094`).
   - For **sequential Tier B streaming** (App 3 `smmu_pin`), `4 KB` pages are
     **2.2× faster** (`4.1 ms` vs `9.2 ms` at 250 MHz) and patch switches are
     **1.5× faster** (`10.0 ms` vs `15.2 ms`) because pin/unpin and page-in
     setup run 4× less often.
2. **250 MHz overclock turns even unoptimized Tier C audio into real-time:**
   At stock `150 MHz`, Tier C synth takes `116.1 ms` for `100 ms` of audio
   (misses real-time). At `250 MHz`, it drops to `71.6 ms` (`71.6% RT`), while
   Tier B `smmu_pin()` uses only `4.1%` of one core — leaving `95.9%` of core
   0 plus all of core 1 free.
3. **QSPI Flash speed dominates random misses at both clocks:** Because
   `clocks.cpp` keeps QSPI Flash M0 near ~50 MHz at both `150 MHz` (`DIV=3`)
   and `250 MHz` (`DIV=5`), random 4 KB Flash misses speed up modestly from
   `650 ms` to `582 ms` (1.12×), whereas CPU-heavy work (3×3 filter, Tier B
   synth, Tier C emulation) scales nearly linearly with clock frequency
   (`1.60–1.66×`).
4. **No-swap CoW works cleanly as long as dirty + 1 streaming frame < pool:**
   In App 1 pass 3, `16 KB` of dirty CoW tiles sat untouched in SRAM while
   `1,024 KB` of clean Flash data streamed through the remaining `160–208 KB`
   of frames with `0` swap writes and `0` data loss.
5. **When to stay on stock Pico 2 vs add PSRAM:**
   - **Stock Pico 2 (`swap = NULL`) is ideal** when your large data is mostly
     read-only in Flash (sprites, fonts, wavetables, lookup tables, weights)
     and your live writable working set fits within ~`150–200 KB` of SRAM,
     while still wanting isolation, guard pages, sparse overcommit, CoW
     overlays, and software watchpoints.
   - **Add PSRAM (or an SPI PSRAM / SD swap backend)** when your simultaneously
     live *dirty* writable buffers exceed ~`200 KB` (for example, multi-MB
     framebuffers, large in-memory recordings, or multi-MB writable databases).

# 6. Building, Configuring & Running

Every `(PAGE_SHIFT, SYS_KHZ)` combination compiles into its own
`build-p$(PAGE_SHIFT)-$(SYS_KHZ)/` folder so 150 MHz and 250 MHz builds coexist
cleanly without `make clean`.

| Variable | Default | Allowed Values & Effect |
| --- | :---: | --- |
| `SYS_KHZ` | `150000` | `150000` (150 MHz @ 1.10 V, official spec, Flash `CLKDIV=3` ~50 MHz), `250000` (250 MHz @ 1.25 V, experimental overclock, Flash `CLKDIV=5` ~50 MHz), `200000` (1.20 V), `120000`, `100000`, `48000` (1.10 V). |
| `PAGE_SHIFT` | `12` | `12` (4 KB pages, 56 frames default) or `10` (1 KB pages, 176 frames default). |
| `FRAMES_KB` | `224` (`p12`) / `176` (`p10`) | Physical SRAM page-frame pool size in KB (must stay within 520 KB SRAM alongside `.image`, PTEs, heap & stack). |
| `EXTRA_DEFS` | *(empty)* | Extra compiler `-D` flags (e.g., `-DPICO2_UART_TX_PIN=4 -DPICO2_UART_RX_PIN=5`). |
| `CROSS` | `arm-none-eabi-` | Toolchain prefix (or prepend toolchain `bin/` to `PATH`). |
| `UOS_TESTS` / `UOS_BUILD` | *(repo path)* | Paths to µOS++ `cortexm-pico2` board sources and RP2350 CMSIS device headers. |
| `TIMEOUT` / `OPENOCD` | `600` | `./run.sh` environment overrides for OpenOCD binary and timeout (seconds). |

From the repository root (`tests/rp2350-pico2-app/`):

```sh
cd tests/rp2350-pico2-app

# Build any of the four standard configurations (150 MHz official / 250 MHz overclock):
make                                   # 4 KB @ 150 MHz (224 KB frames)
make SYS_KHZ=250000                    # 4 KB @ 250 MHz (224 KB frames)
make PAGE_SHIFT=10                     # 1 KB @ 150 MHz (176 KB frames)
make PAGE_SHIFT=10 SYS_KHZ=250000      # 1 KB @ 250 MHz (176 KB frames)

# Flash and run on an attached standard Pico 2 via Raspberry Pi Debug Probe:
./run.sh build-p12-150000/smmu-pico2-app.elf
./run.sh build-p12-250000/smmu-pico2-app.elf
./run.sh build-p10-150000/smmu-pico2-app.elf
./run.sh build-p10-250000/smmu-pico2-app.elf
```

To regenerate all documentation PDFs (including `docs/PICO2-STANDARD-APP.pdf`):

```sh
./docs/build-pdf.sh
```

**Companion documentation:**

- `docs/SOFTWARE-MMU.md` — Core `smmu` architecture, instruction emulator, and micro-benchmarks.
- `docs/RP2350-PIZERO-APP.md` — 8 MB PSRAM swap real-application suite on Pi-Zero RP2350B (`tests/rp2350-pizero-app/`).
- `docs/RP2350-PIZERO-SDSWAP.md` — Up to **1 GB microSD swap** & persistent disk-backed `mmap` on Pi-Zero RP2350B (`tests/rp2350-pizero-sdswap/`).
- `docs/TLB-SMMU.md` — Standalone `libtlb_smmu.a` (256 MB 2-level page tables, ASID Soft-TLB, POSIX SHM), `RP2350-UnixLite`, heterogeneous ARM Cortex-M33 + Hazard3 RISC-V mode, and the ARM / RISC-V root choice (`tlb_smmu/`).
