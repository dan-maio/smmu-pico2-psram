---
title: "SD-Card Swap Software MMU (Up to 1 GB) on the Waveshare RP2350-PiZero"
subtitle: "microSD formatting, bare-metal SPI1 block driver internals, 1 GB swap architecture, persistent disk-backed mmap, and measured RP2350B results"
date: "14 December 2026"
---

# 1. Overview

`tests/rp2350-pizero-sdswap/` extends the `smmu` software MMU on the
**Waveshare RP2350-PiZero** (RP2350B, 520 KB SRAM, 16 MB QSPI Flash, 8 MB QSPI
PSRAM on GPIO47, onboard microSD/TF slot) to use a **microSD card as a swap
and persistent disk backend up to 1 GB (`1,024 MiB` = `262,144 × 4 KB` swap
slots)**.

On a desktop OS (Linux, BSD, macOS), virtual memory spans three physical tiers:
fast volatile RAM, larger volatile swap, and a persistent replaceable disk.
`tests/rp2350-pizero-sdswap/` completes that same hierarchy on a Cortex-M33
microcontroller:

| Tier / Storage | Capacity | 4 KB Page Latency (Measured) | Persistent? | Endurance | Best Role in `smmu` |
| --- | ---: | ---: | :---: | --- | --- |
| **Internal SRAM** | 520 KB | ~12–19 µs copy (0.016 µs/word) | No | Unlimited | Active page frames, page tables, stacks, code |
| **QSPI PSRAM** (Pi-Zero) | 8 MB | **~130–160 µs** (26–32 MB/s) | No | Unlimited | Fast volatile swap for hot working sets `<= 8 MB` |
| **On-board QSPI Flash** | 4–16 MB | ~200 µs read / **~50,000 µs write** | Yes | ~100k cycles/sector | **Read-only** demand-paged assets & CoW sources (never swap) |
| **microSD via SPI1 (25 MHz)** | **Up to 1 GB** swap / multi-GB files | **2.1 ms read / 2.3 ms write** (1.7–1.9 MB/s) | **Yes** | ~50–100+ TBW (FTL, replaceable) | Persistent `SMMU_MAP_BACKEND` files (`mmap`) & large cold swap `> 8 MB` |

Why microSD beats on-board QSPI Flash for writable virtual memory:

- **True disk persistence:** Mapping a region with `SMMU_MAP_BACKEND` and
  calling `smmu_sync()` flushes dirty pages straight to disk so arrays survive
  reboots and power loss.
- **Replaceable & ~500× higher endurance:** A 32 GB (or High-Endurance / A1)
  microSD card spreads writes across `32,000 MB` via its internal Flash
  Translation Layer (FTL), and a worn card swaps out for $5 instead of wearing
  out the soldered QSPI Flash chip.
- **No XIP Flash lockout:** Because the microSD sits on **SPI1** (independent
  of the QSPI XIP bus), page writes never freeze Flash execution or pause Core
  1.
- **20× faster writes than raw NOR Flash:** Multi-block `CMD25` writes take
  **~2.3 ms** per 4 KB page vs ~50–60 ms for a 4 KB QSPI NOR sector erase +
  program.

# 2. microSD Card Formatting & Partition Design

## 2.1 Choosing the Right Format

| Format Option | Best For | PC Readable? | Power-Loss Safety | `smmu` Page Speed |
| --- | --- | :---: | :---: | --- |
| **2-Partition MBR: FAT32 + Raw Swap (`0x82`)** *(used here)* | Combined PC-readable files + zero-overhead 1 GB swap | Partition 1: **Yes** | **High** (swap writes never touch FAT tables) | **Fastest** (`LBA = base + (offset >> 9)`) |
| **FAT32 + pre-allocated contiguous file (`f_expand`)** | PC-readable persistent `SMMU_MAP_BACKEND` files (`telemetry.bin`) | **Yes** | Good (no FAT mutations during paging) | Fast (1 contiguous 8-sector transfer) |
| **LittleFS** | Frequent file creation/resizing under abrupt power loss | No (needs FUSE) | **Excellent** (CoW journaled) | Moderate (CTZ skip-list lookups) |

The **2-partition 4 MiB-aligned MBR layout** mirrors a Raspberry Pi running
Linux:

| Partition | MBR Type | Alignment & Size (on 32 GB Card) | Purpose |
| --- | :---: | --- | --- |
| **Partition 1** (`/dev/sdX1`) | FAT32 (`0x0C`) | Starts at `4 MiB` (`LBA 8192`), 32 KB clusters (`29,408 MiB`) | Normal PC-readable storage (logs, configs, exports, optional contiguous `mmap` files) |
| **Partition 2** (`/dev/sdX2`) | Raw swap (`0x82`) | `4 MiB`-aligned at end of card (`LBA 60,235,776`), **1,024 MiB (1 GB)** | Auto-discovered by `sdcard.cpp` from MBR Sector 0; zero FS overhead, direct LBA mapping |

## 2.2 Formatting Script (`format-sdcard.sh`)

Run once on your Linux host (the script checks `/sys/block/<dev>/removable == 1`,
refuses mounted or non-removable disks, and requires interactive `YES`
confirmation unless `YES=1`):

```sh
sudo ./tests/rp2350-pizero-sdswap/format-sdcard.sh /dev/sdj
# Optional custom swap size (16..1024 MiB; default 1024 MiB = 1 GB):
sudo ./tests/rp2350-pizero-sdswap/format-sdcard.sh /dev/sdj 1024
```

What `format-sdcard.sh` does internally:

1. Queries total 512-byte sectors via `blockdev --getsz`.
2. Aligns Partition 1 start to `8,192` sectors (`4 MiB`), aligns the card end
   down to a `4 MiB` boundary, places Partition 2 (`type=82`) at
   `END_ALIGNED - (SWAP_MIB * 2048)` sectors, and gives all remaining space to
   Partition 1 (`type=0c`).
3. Wipes old partition signatures (`wipefs -a`), writes the DOS/MBR table with
   `sfdisk --unit S`, and refreshes the kernel partition table (`partprobe`).
4. Formats Partition 1 with `mkfs.vfat -F 32 -s 64 -n RP2350DATA` (`64 × 512 B`
   = 32 KB clusters).
5. Zeroes the first 1 MiB of Partition 2 so initial reads are clean.

**Card selection tips:**

- Any **SDHC/SDXC** card (4 GB to 128+ GB; block-addressed `CCS=1`) works.
- Prefer **Application Performance Class A1 or A2** (or **High Endurance**)
  microSD cards — they are specifically optimized for random **4 KB** read/write
  IOPS, which is exactly what an MMU page fault generates.
- Always keep `PAGE_SHIFT=12` (**4 KB pages**) with SD cards so every page
  maps cleanly to `8 × 512 B` SD sectors and avoids sub-page write
  amplification inside the card's FTL.

# 3. Hardware Wiring & Bare-Metal SPI1 SD Driver Implementation

`tests/rp2350-pizero-sdswap/sdcard.h` and `sdcard.cpp` implement a
self-contained, bare-metal RP2350B **SPI1 (PL022 SSP)** SDHC/SDXC driver with
zero `pico-sdk` dependency.

## 3.1 Waveshare RP2350-PiZero Pin Map

| Signal | RP2350B GPIO | Peripheral / Pad Configuration in `sdcard.cpp` / `Makefile` |
| --- | :---: | --- |
| `SDIO_SCK` (CLK) | **GPIO 30** | `SPI1_SCK` (AF1), 8 mA drive, fast slew, Schmitt |
| `SDIO_CMD` (MOSI / DI) | **GPIO 31** | `SPI1_TX` (AF1), 8 mA drive, pull-up, fast slew, Schmitt |
| `SDIO_D0` (MISO / DO) | **GPIO 40** | `SPI1_RX` (AF1), input + pull-up, Schmitt |
| `SDIO_D1` | **GPIO 41** | SIO input + pull-up (prevents floating into SDIO mode) |
| `SDIO_D2` | **GPIO 42** | SIO input + pull-up |
| `SDIO_D3` (CS) | **GPIO 43** | SIO output via `SIO_GPIO_HI_OUT_SET/CLR` (`+0x01C`/`+0x024`), 8 mA, pull-up |
| Activity LED | **GPIO 5** | `-DPICO2_LED_PIN=5` (`led.cpp`): rapid ~20 Hz blink on SD read/write |
| QSPI PSRAM CS | **GPIO 47** | `-DPICO2_PSRAM_CS_PIN=47` (must be set! Default `0` clobbers `UART0_TX`) |
| UART0 Console | **GPIO 0 / 1** | `115200 8N1` (`-DPICO2_UART_TX_PIN=0 -DPICO2_UART_RX_PIN=1`) |

> **Critical RP2350B high-GPIO note:** GPIOs `32..47` live in the upper 32-bit
> word of the SIO registers (`SIO_GPIO_OUT_SET + 4 = 0xD000001C`,
> `SIO_GPIO_OUT_CLR + 4 = 0xD0000024`, `SIO_GPIO_OE_SET + 4 = 0xD000003C`, bit
> `pin & 31`). In addition, every RP2350 pad resets with `PADS_BANK0.ISO` (bit
> 8) set; `gpio_config()` clears `ISO` before enabling SPI1 or SIO.

## 3.2 SPI1 Controller & SD v2.0 Initialization Sequence

1. **Peripheral reset & clock (`SPI1_BASE = 0x40088000`):**
   Clears `RESETS_RESET` bits `6` (`IO_BANK0`), `9` (`PADS_BANK0`), and `19`
   (`SPI1` — note RP2350 uses bit **19**, not RP2040's bit 17) and waits for
   `RESETS_DONE`.
2. **Dynamic PL022 baud calculation (`spi1_set_baud()`):**
   Because `clk_peri == clk_sys` (`150 MHz` or `250 MHz`), `spi1_set_baud()`
   solves `f_SCK = clk_peri / (CPSDVSR * (1 + SCR)) <= target_hz` with even
   `CPSDVSR` (`2..254`):
   - **Identification phase:** `300 kHz` (`<= 400 kHz` SD spec).
   - **Data phase:** `SD_SPI_MHZ` (default **25 MHz**: exact `150 / 6 = 25.0 MHz`
     at 150 MHz and exact `250 / 10 = 25.0 MHz` at 250 MHz).
3. **SD v2.0 SPI handshake (`sd_init()`):**
   - Drives CS high (`GPIO 43 = 1`) and clocks 16 dummy `0xFF` bytes (128
     clocks, exceeding the `>= 74`-clock power-up minimum).
   - `CMD0 (arg 0, CRC 0x95)` → waits for `R1 == 0x01` (Idle, up to 10 tries).
   - `CMD8 (arg 0x000001AA, CRC 0x87)` → verifies `R1 == 0x01` and echo
     `0x01AA` (SD v2.0+ voltage check).
   - Loops `CMD55 (0)` + `ACMD41 (0x40000000, HCS=1)` up to 1.5 s until
     `R1 == 0x00` (card initialized).
   - `CMD58 (0)` → reads 4-byte OCR and records `CCS` (bit 30: `1` = SDHC/SDXC
     512-byte block addressing, `0` = SDSC byte addressing).
   - `CMD9 (0)` → reads 16-byte CSD v2.0 (`CSD_STRUCTURE == 1`) and computes
     exact card capacity: `total_sectors = (C_SIZE + 1) * 1024`,
     `capacity_mib = (C_SIZE + 1) / 2`.
   - Ramps SPI1 to `SD_SPI_MHZ` (25.0 MHz).
4. **Pipelined Multi-Block 4 KB Transfers (`sd_read_sectors` / `sd_write_sectors`):**
   - Each 4 KB `smmu` page (`8 × 512 B` sectors) transfers in **one multi-block
     command** (`CMD18` + `CMD12` for reads; `CMD25` + `0xFC` block tokens +
     `0xFD` stop token + busy wait for writes) instead of 8 separate single-block
     commands — cutting command and inter-sector overhead drastically.
   - `spi_read_block()` and `spi_write_block()` keep the PL022's 8-entry TX/RX
     FIFOs saturated concurrently (`tx_left + 4 >= rx_left`) to sustain
     ~1.9 MB/s reads and ~1.7 MB/s writes on a 25 MHz SPI bus. Note that RX
     FIFO drains explicitly assign `uint32_t sink = reg(SSPDR); (void)sink;`
     because C++20 `(void)volatile_lvalue` elides the read.
   - `sd_be_read()` / `sd_be_write()` automatically retry once on a transient
     SPI/card error and track `reads`, `writes`, and `io_errors` counters in
     `sd_be_ctx_t`.
5. **MBR Sector 0 Auto-Discovery (`sd_init()`):**
   - Reads `LBA 0` via `CMD17`, checks the `0x55 0xAA` boot signature, logs all
     non-empty partitions (`446 + i * 16`), selects the first partition with
     `type == 0x82`, aligns its size down to 4 KB pages, and clamps it to
     `SMMU_SD_MAX_SWAP_BYTES = 1,073,741,824` (`1,024 MiB = 1 GB`).
6. **GP5 Activity LED (`sd_led_begin()` / `sd_led_idle()` / `sd_activity_led_off()`):**
   - On every `sd_read_sectors()` or `sd_write_sectors()`, `sd_led_begin()`
     turns GP5 on immediately at the start of a transfer and toggles GP5 every
     `25 ms` (using DWT `CYCCNT`, giving a crisp **~20 Hz** rapid blink during
     sustained swap I/O). On transfer exit, `sd_led_idle()` (and
     `sd_activity_led_off()`) turns GP5 off immediately so the LED illuminates
     strictly during active microSD I/O.

# 4. Core `smmu` 1 GB Swap Architecture & Usage Guide

## 4.1 `smmu` 1 GB Swap Extension (Zero Extra PTE Overhead)

Previously, `smmu_pte_t` stored `uint16_t slot` (max `65,535` slots = `256 MB`
at 4 KB pages) alongside 3 unused padding bytes. Reordering `smmu_pte_t` in
`smmu/include/smmu/smmu.h` promotes `slot` to `uint32_t` while keeping
**`sizeof(smmu_pte_t) == 8` bytes** (zero extra memory in any existing suite):

```c
#define SMMU_MAX_SWAP_SLOTS (1u << 18) /* 262,144 x 4 KB = 1 GB */

typedef struct smmu_pte {
  uint16_t frame; /* valid when SMMU_PTE_PRESENT */
  uint8_t  flags; /* PRESENT | ACCESSED | DIRTY */
  uint8_t  pad;
  uint32_t slot;  /* 1-based swap slot (0 = none), up to 262,144 */
} smmu_pte_t;     /* still exactly 8 bytes */
```

- **Circular FIFO slot allocator (`G.swap_hand` in `smmu-core.c`):**
  `slot_alloc_l()` resumes scanning from `G.swap_hand` instead of word `0` on
  every eviction, making allocation `O(1)` amortized across the 32 KB
  `swap_bitmap` (`8,192` words = `262,144` bits = **1 GB** at 4 KB pages) and
  naturally spreading writes sequentially across the SD swap partition.
- **Safety guard preserved (`SMMU_BE_SLOW`):** `smmu_init()` still rejects
  `SMMU_BE_SLOW`, `SMMU_BE_WEAR_LIMITED`, and `SMMU_BE_READONLY` as `cfg.swap`
  so preemptive RTOS builds cannot accidentally block interrupts for
  milliseconds inside `MemManage`. Bare-metal synchronous polling passes
  `flags = 0` to `smmu_backend_sdcard_init()` to opt in explicitly.

## 4.2 Using microSD Swap & Persistent `mmap` in Your Own Application

### Mode A — Up to 1 GB Volatile Swap (`cfg.swap = &swap_be`)

```c
#include "sdcard.h"
#include <smmu/smmu.h>

static uint8_t      s_frames[40 * 4096] __attribute__((aligned(16))); /* 160 KB */
static smmu_frame_t s_fdesc[40];
static smmu_pte_t   s_global_pte[(32u << 20) >> 12]; /* 64 KB for 32 MB window */
static uint32_t     s_swap_bitmap[SMMU_MAX_SWAP_SLOTS / 32u]; /* 32 KB = 1 GB */

sd_info_t sd;
if (sd_init(&sd) != 0 || !sd.has_swap_part) { /* handle missing card / part 0x82 */ }

smmu_backend_t swap_be;
sd_be_ctx_t    swap_ctx;
smmu_backend_sdcard_init(&swap_be, &swap_ctx, sd.swap_lba, sd.swap_bytes, 0);

smmu_config_t cfg = {
  .window_base  = 0x60000000u,
  .window_size  = 32u << 20,      /* 32 MB virtual window per space */
  .page_shift   = 12,             /* 4 KB pages (matches 8 x 512 B SD blocks) */
  .frame_memory = s_frames,
  .frame_desc   = s_fdesc,
  .nframes      = 40,
  .swap         = &swap_be,       /* up to 1,024 MiB on microSD Partition 2 */
  .swap_bitmap  = s_swap_bitmap,
  .global_pte   = s_global_pte,
  .mpu_region   = 6,
};
smmu_init(&cfg);
smmu_mpu_install();

/* Map a 16 MB anonymous array (2x larger than 8 MB PSRAM!) and use normal C: */
smmu_map(smmu_global_space(), 0x60000000u, 16u << 20,
         SMMU_PROT_RW, SMMU_MAP_ANON, NULL, NULL, 0);
volatile uint32_t *big = (volatile uint32_t *)0x60000000u;
big[0] = 42;
big[(16u << 20) / 4u - 1u] = 99; /* transparently paged via microSD swap */
```

### Mode B — Persistent Disk-Backed Virtual Array (`SMMU_MAP_BACKEND` + `smmu_sync`)

To keep data **across reboots** (like Linux `mmap()`), wrap any 4 KB-aligned
LBA range (a reserved slice of Partition 2, or the starting LBA of a
pre-allocated contiguous FAT32 file created with FatFS `f_expand()`):

```c
smmu_backend_t disk_be;
sd_be_ctx_t    disk_ctx;
uint32_t bytes = 256u << 10; /* 256 KB persistent region */
uint32_t lba   = sd.swap_lba + ((sd.swap_bytes - bytes) >> 9);

smmu_backend_sdcard_init(&disk_be, &disk_ctx, lba, bytes, 0);
smmu_map(smmu_global_space(), 0x60000000u, bytes,
         SMMU_PROT_RW, SMMU_MAP_BACKEND, NULL, &disk_be, 0);

volatile uint32_t *hdr = (volatile uint32_t *)0x60000000u;
hdr[1] = (hdr[0] == 0x534D4D44u) ? (hdr[1] + 1u) : 1u; /* persists across resets! */
hdr[0] = 0x534D4D44u;

/* Flush all dirty resident pages cleanly to the microSD card: */
smmu_sync(smmu_global_space(), 0x60000000u, bytes);
```

### Choosing Between Persistent and Volatile Large Arrays (> 12 MB)

You can maintain **many large arrays (`> 12 MB`, `16–32 MB` each, `64+ MB`
combined, up to `1 GB` total)** that are either persistent across reboots or
volatile scratch RAM:

| Need | How to Map It | Persists Across Reboot? | Practical Limit |
| --- | --- | :---: | --- |
| **Big persistent, reusable array** (databases, logs, maps, recordings, lookup tables) | `SMMU_MAP_BACKEND` + `smmu_backend_sdcard_init()` + `smmu_sync()` | **Yes** (saved on SD card) | Up to `WIN_SIZE` per array (**32 MB** default; 64+ MB if widened), **1 GB** in Part 2 (or multi-GB via contiguous FAT32 files in Part 1) |
| **Big temporary / scratch array** (working buffers, intermediate results) | `SMMU_MAP_ANON` with SD `cfg.swap` | No (zeroed on boot) | Up to **1 GB** total active dirty pages (`262,144 × 4 KB`) |
| **Many separate arrays** | Place at non-overlapping offsets in `0x60000000`–`0x61FFFFFF`, **or** give each module its own `smmu_space_t` (each gets a full 32 MB window) | Depends on `BACKEND` vs `ANON` | Each 32 MB space costs 64 KB of PTEs in SRAM (or place PTEs in the 8 MB PSRAM for dozens of spaces) |

**Three rules for fast, safe multi-megabyte persistent arrays:**

1. **Use `SMMU_MAP_BACKEND` + `smmu_sync()` for persistence:** Dirty pages
   flush automatically to the SD card on eviction and whenever you call
   `smmu_sync(space, va, len)`. Store a small `{magic, version, crc}` header at
   element `[0]` so on boot your firmware knows whether to reuse the saved
   array or initialize it fresh (as demonstrated by `boot_count` in Stage 5).
2. **Use Tier C (`arr[i]`) for random/sparse access, Tier B (`smmu_pin()`) for
   bulk scans:** Random misses cost ~2.1–2.3 ms to fetch 4 KB from microSD
   (1.7–1.9 MB/s); pinning a page runs your inner loop at full native 250 MHz
   SRAM speed with zero per-element faults.
3. **Keep hard real-time ISRs separate:** Because bare-metal SD faults poll
   SPI1 for ~2–10 ms with interrupts masked, keep fast real-time tasks
   (audio/USB) on Core 1 or use an RTOS pager thread (`SMMU_BE_SLOW`) if you
   need microsecond IRQ latency on the same core.

## 4.3 Static SRAM Footprint (`PAGE_SHIFT=12`, 32 MB Window, 1 GB Swap)

| Region | Size | Purpose |
| --- | ---: | --- |
| `.image` | 26.0 KB | RAM-executed code, `smmu`, SPI1 SD driver, LED, vectors |
| `s_frames` | 160.0 KB | 40 × 4 KB physical SRAM page frames |
| `s_global_pte`, `s_pte_a`, `s_pte_b` | 192.0 KB | 3 × 32 MB address spaces (8,192 × 8 B PTEs each) |
| `s_swap_bitmap` | 32.0 KB | 262,144 bits = **1 GB** SD swap tracking |
| `.heap` + `.stack` + misc `.bss` | 49.5 KB | Heap (16 KB), stack (24 KB), I/O buffers & state |
| **Total SRAM used** | **459.5 KB** | **60.5 KB free headroom** out of 520 KB SRAM |

*Tuning tip:* If your app needs only a single 16 MB space (no multi-tenant
spaces), `s_global_pte` drops to `32 KB`, freeing `160 KB` of SRAM so you can
enlarge `s_frames` to `320 KB` (80 × 4 KB frames) — cutting SD swap traffic
dramatically! Conversely, if your swap partition is 128 MB instead of 1 GB,
`s_swap_bitmap` shrinks from `32 KB` to `4 KB`.

## 4.4 How Large Virtual Arrays (12–64 MB) Are Declared, Constructed, and Used in C

You **never** declare a multi-megabyte C array like `static log_rec_t log[393216];`
— the linker would try to place it in `.bss` (520 KB SRAM) and immediately fail
to link. Instead, `smmu` builds **virtual arrays** in four steps (shown here
using the 12.1 MB multi-tenant array from `tests/rp2350-pico2-app/app-telemetry.c`;
the exact same pattern drives the 16 MB and 64 MB SD-swapped arrays in
`tests/rp2350-pizero-sdswap/main.c`):

**Step 1 — Reserve a Virtual Address Window (No Real RAM Behind It)**

At boot, `smmu` configures the Cortex-M33 MPU so the virtual window
(`0x60000000`–`0x607FFFFF` for 8 MB, or `0x60000000`–`0x61FFFFFF` for 32 MB —
where no physical RAM exists on RP2350) is marked *No-Access*. Any read or
write in that range automatically triggers a `MemManage` fault handled by
`smmu`. In C, you simply choose offsets inside that window:

```c
#define LOG_VA    0x60000000u   /* start of 6 MB array */
#define LOG_SIZE  (6u << 20)    /* 6 MB = 393,216 x 16-byte structs */
#define GUARD_VA  0x60600000u   /* 4 KB left unmapped (catches overflow) */
#define KV_VA     0x60601000u   /* 64 KB hash table */
```

At this point, **0 bytes of SRAM** have been used.

**Step 2 — Declare Only the Page Tables in SRAM (Not the Multi-MB Data)**

Each address space owns only a compact page table mapping virtual page numbers
to physical SRAM frames or swap slots:

```c
static smmu_space_t s_space_a, s_space_b;
static smmu_pte_t   s_pte_a[APP_WIN_SIZE >> PAGE_SHIFT];
static smmu_pte_t   s_pte_b[APP_WIN_SIZE >> PAGE_SHIFT];
```

- With **4 KB pages**, `8 MB` needs `2,048 × 8 B = 16 KB` of PTEs (`32 MB`
  needs `8,192 × 8 B = 64 KB`).
- With **1 KB pages**, `8 MB` needs `8,192 × 8 B = 64 KB` of PTEs.

**Step 3 — "Construct" the Virtual Arrays with `smmu_map()` (0 Frames Allocated)**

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

`SMMU_MAP_ANON` means *anonymous demand-zero memory*. `smmu_map()` allocates
**zero physical frames** and **zero swap slots** — it only marks the PTEs as
valid and not yet resident. Across both spaces, `12.1 MB` (or `64 MB` in
`rp2350-pizero-sdswap`) is reserved using 0 bytes of data SRAM so far.

**Step 4 — Cast the Virtual Address to a Normal C Pointer and Index It**

```c
smmu_activate(&s_space_a);
log_rec_t *log = (log_rec_t *)LOG_VA;

log[0].seq      = 1;       /* touches page 0          -> allocates 1 frame */
log[393215].seq = 0xA007;  /* touches +6 MB - 16 B    -> allocates 1 frame */

/* Switching spaces reuses the exact same pointer for a separate array: */
smmu_activate(&s_space_b);
((log_rec_t *)LOG_VA)[393215].seq = 0xB007; /* separate physical backing */
```

**What Happens Inside the CPU on `log[393215].seq = 0xA007`**

1. The CPU executes `STR` to address `0x605FFFF0` (`0x60000000 + 393215 * 16`).
2. The MPU blocks it and raises a `MemManage` fault into `smmu`.
3. `smmu` looks up page `0x5FF` in the currently active space (`s_space_a`).
4. Seeing an `ANON` (not-present) PTE, `smmu` pops one free SRAM frame
   (evicting an older dirty page to PSRAM or microSD swap if the frame pool is
   full), zeros it, records it in `s_pte_a[0x5FF]`, emulates the `STR`, and
   returns to the next instruction.
5. Every untouched page in between consumes **0 bytes** of SRAM and **0 swap
   slots**.

**Important Capacity Limits to Keep in Mind**

- **Sparse / reserved index space:** Up to `window_size` per space (`8 MB` or
  `32 MB` here) multiplied by the number of private address spaces.
- **Simultaneously written (dirty) data:**
  - **Standard Pico 2 (`swap = NULL`):** Live dirty pages must fit inside the
    SRAM frame pool (`176–224 KB`; `80–180 KB` used for 12.1 MB reserved).
  - **Pi-Zero RP2350B (`swap = 8 MB PSRAM`):** Live dirty pages spill
    automatically into PSRAM up to **~8 MB** at ~0.14 ms/page.
  - **Pi-Zero RP2350B (`swap = 1 GB microSD`):** Live dirty pages spill onto
    the microSD swap partition up to **1,024 MiB (1 GB)** at ~2.1–2.3 ms/page,
    and `SMMU_MAP_BACKEND` regions persist across power cycles.

## 4.5 Practical Caveats & Design Guidelines

- **Interrupt latency (bare-metal vs RTOS):** In this bare-metal suite,
  `smmu_port_lock()` masks interrupts (`cpsid i`) while a 4 KB SD page is read
  or written (~2.1–2.3 ms typical, occasionally 20–100 ms on an SD internal
  garbage-collection spike). That is ideal for batch/data-logging/database
  workloads on a dedicated core, but if you run USB, audio DMA, or hard
  real-time ISRs on the same core under an RTOS, move SD transfers into a
  normal-priority **pager thread** (`SMMU_BE_SLOW`, see `docs/SOFTWARE-MMU.md`
  section 7.5) or pin hot buffers with `smmu_pin()` on Core 1.
- **Power-loss hygiene:** Always call `smmu_sync()` after committing important
  records to an `SMMU_MAP_BACKEND` mapping (and include a magic + CRC32 or
  version counter in your header). Because Partition 2 is raw (no FAT table),
  an unexpected power cut during anonymous swap never corrupts Partition 1's
  FAT32 filesystem.
- **Use Tier B (`smmu_pin()`) for sequential disk scans:** Just like with
  PSRAM, `smmu_pin()` eliminates per-word fault emulation overhead so the CPU
  runs at full SRAM speed once a 4 KB page arrives from the SD card.

# 5. Five-Stage Suite & Measured Hardware Results

`tests/rp2350-pizero-sdswap/main.c` executes five end-to-end verification and
benchmark stages:

1. **Stage 1 — microSD SPI1 Init & MBR Auto-Discovery:** Detects SDHC/SDXC
   capacity via `CMD9`, ramps SPI1 to 25.0 MHz, parses MBR Sector 0 to locate
   Partition 2 (`type 0x82`), clamps swap to `<= 1,024 MiB` (`1 GB`), and
   confirms `SMMU_BE_SLOW` is still rejected by `smmu_init()`.
2. **Stage 2 — Raw 4 KB Page Throughput & 1 GB Boundary Check:** Benchmarks
   64 × 4 KB sequential writes and reads, then writes and verifies the **final
   slot `262,143` at `1,024 MiB - 4 KB`** (LBA `62,332,920`) to prove full
   32-bit offset and LBA addressing with zero 16-bit wrap.
3. **Stage 3 — 16 MB Active Dirty Array Over SD Swap (2× > 8 MB PSRAM):** Maps
   a 16 MB `SMMU_MAP_ANON` array at `0x60000000`, writes 1,024 KB of active
   dirty pages strided across the full 16 MB (6.4× larger than the 160 KB SRAM
   frame pool), verifies bit-exact recall after SD swap-out/swap-in in Tier C,
   and runs a 256 KB Tier B `smmu_pin()` full-page verify pass.
4. **Stage 4 — Multi-Tenant Isolation Over SD Swap (64 MB Virtual):** Creates
   two private 32 MB spaces (`sd-A` and `sd-B`) at identical virtual addresses
   (`0x60000000`–`0x61FFFFFF` = **64 MB combined**), writes 512 KB of combined
   dirty pages forcing both spaces to swap to separate SD slots, and verifies
   zero cross-tenant leakage.
5. **Stage 5 — Persistent Disk-Backed `SMMU_MAP_BACKEND` + `smmu_sync()`:**
   Maps the top 256 KB slice of Partition 2 as `SMMU_MAP_BACKEND`, increments a
   persistent `boot_count` counter (survives reboots), writes 64 pages (> 40
   SRAM frames), calls `smmu_sync()`, unmaps completely, remaps cold from SD,
   and verifies bit-exact disk persistence.

## 5.1 Measured Results on Waveshare RP2350-PiZero + 32 GB microSD

Measured on real **Waveshare RP2350-PiZero (RP2350B rev 3, 16 MB Flash,
520 KB SRAM, 8 MB PSRAM on GPIO47)** with a **32 GB SDHC/SDXC microSD card
(`30,436 MiB`, MBR Partition 1 FAT32 `29,408 MiB` + Partition 2 raw swap
`1,024 MiB` at LBA `60,235,776`)** over SPI1 at **25.0 MHz** (`4 KB` pages,
`160 KB` / 40 SRAM frames, `32 MB` virtual window per space):

| Metric | 4 KB @ 150 MHz | 4 KB @ 250 MHz |
| --- | ---: | ---: |
| SPI1 clock (`clk_peri / div`) | 25.0 MHz (`150 / 6`) | 25.0 MHz (`250 / 10`) |
| **Stage 1**: MBR auto-discovered swap | 1,024 MiB (262,144 × 4 KB) | 1,024 MiB (262,144 × 4 KB) |
| **Stage 2**: 64 × 4 KB sequential write | 2,309 µs/page (1,731 KB/s) | 2,309 µs/page (**1,732 KB/s**) |
| **Stage 2**: 64 × 4 KB sequential read | 2,307 µs/page (1,733 KB/s) | 2,093 µs/page (**1,910 KB/s**) |
| **Stage 2**: Far-end slot `262,143` (`1024 MiB - 4 KB`) | **PASS** | **PASS** |
| **Stage 3**: 16 MB Tier C write (`1,024 KB` dirty, 216 out) | 559 ms | **528 ms** |
| **Stage 3**: 16 MB Tier C verify (256 SD swap-ins, 0 bad) | 571 ms | **561 ms** |
| **Stage 3**: Tier B `smmu_pin` full-page RW (`256 KB`, 64 out/in) | 293 ms | **285 ms** |
| **Stage 4**: Multi-tenant 2 × 32 MB (**64 MB virtual**, 512 KB dirty) | 616 ms | **549 ms** |
| **Stage 5**: 256 KB persistent `SMMU_MAP_BACKEND` + `smmu_sync` | **PASS** (`boot_count` persisted) | **PASS** (`boot_count` persisted) |
| **Total suite time** | 2,787 ms | **2,649 ms** |
| **SD I/O totals / errors / checks** | 513 rd, 513 wr, **0 err**, **168/168 PASS** | 513 rd, 513 wr, **0 err**, **168/168 PASS** |

**Key findings:**

- **SPI1 wire speed dominates latency:** Both `150 MHz` and `250 MHz` run SPI1
  at `25.0 MHz`, so total runtime is ~2.65–2.79 s in both cases (~2.1–2.3 ms
  per 4 KB page vs ~0.14 ms on QSPI PSRAM — ~15× slower than PSRAM, yet ~20×
  faster than QSPI NOR Flash sector writes and **128× larger** than 8 MB
  PSRAM).
- **True disk persistence verified across resets:** Stage 5 persisted and
  incremented `persistent boot count` from `1` → `2` → … → `6` across flashes
  and board resets with zero data loss.
- **Full 1 GB slot space verified:** Writing and reading slot `262,143`
  (`1,024 MiB - 4 KB` into Partition 2) passed cleanly with zero truncation.

## 5.2 Scientific Computing Demo: Blocked 1500 × 1500 `double` Linear Solver (`tests/rp2350-pizero-sdmat/`)

To prove microSD-backed `smmu` on a genuine out-of-core numerical workload that
cannot fit in either SRAM (520 KB) or PSRAM (8 MB),
`tests/rp2350-pizero-sdmat/` adapts the µOS++ `smp-mat-test` block Gaussian
elimination solver to **single-CPU bare-metal IEEE-754 `double` precision** at
**`N = 1500`, `B = 50` (`30 × 30 = 900` blocks)**:

- **Matrix footprint:** `1500 × 1500 × 8 B = 18,000,000 B` (`17.17 MiB` raw;
  `18,432,000 B` / **`17.58 MiB` block-tiled** across `900` contiguous 5-page
  blocks = `4,500 × 4 KB` pages) — **34.6× larger than SRAM** and **2.2× larger
  than 8 MB PSRAM**.

### 5.2.1 How the `1500 × 1500` `double` Matrix Is Constructed

Instead of declaring a 17.6 MiB C array (which cannot link into 520 KB SRAM) or
keeping two copies of `A` to compare against a second classical solver,
`generate_system()` in `tests/rp2350-pizero-sdmat/main.c` constructs a
well-conditioned, strictly diagonally dominant linear system `A * x = b` with a
known exact solution `x_true` directly into virtual memory:

1. **Planted exact solution (`s_x_true[1500]`, 12 KB in SRAM):**
   ```c
   s_x_true[i] = 1.0 + 0.01 * (double)((i % 200) - 100); /* ranges 0.00..1.99 */
   ```
2. **Deterministic, stateless off-diagonal entries (`offdiag_val(r, c)`):**
   Every off-diagonal element `A(r, c)` (`r != c`) is computed from a fast
   32-bit integer hash of `(r, c)` mapped onto `[-5.0, +5.0]`. Because the hash
   depends only on `(r, c)` (not on sequential `rand()` state), Stage 3 can
   regenerate any row of the original `A` on the fly to compute the exact
   residual `||A * x - b||_inf` without storing a second 17.6 MiB backup copy
   of `A`!
3. **Row-block-by-row-block strict diagonal dominance:**
   For each block row `br = 0..29`:
   - First, generate all 29 off-diagonal `50 × 50` blocks `bc != br` into the
     20 KB SRAM scratch buffer `s_Aij[50][50]`, simultaneously accumulating:
     - `row_abs_sum[r] += fabs(v)` for each of the 50 rows in `br`, and
     - `s_b[gr] += v * s_x_true[gc]` for the exact right-hand side `b = A * x_true`.
   - Write each finished `50 × 50` block into virtual memory via
     `set_block(br, bc, s_Aij)` (`smmu_write()`).
   - Finally, generate the diagonal block `(br, br)`, setting every diagonal
     entry to `A[gr][gr] = row_abs_sum[r] + 5.0` (guaranteeing strict diagonal
     dominance and zero singular pivots), finish `s_b[gr]`, and write
     `(br, br)` into virtual memory.
   - Save an untouched copy of `s_b` into `s_b_orig[1500]` (12 KB in SRAM) for
     Stage 3 residual verification.

### 5.2.2 Block-Tiled Virtual Memory Layout (Why Tiling Saves 30× SD I/O)

In `main.c`, the entire `17.58 MiB` matrix is reserved as a single anonymous
virtual mapping (`SMMU_MAP_ANON`) inside the `24 MB` `smmu` window
(`0x60000000`–`0x617FFFFF`, `48 KB` of PTEs in SRAM):

```c
#define BLOCK_BYTES  (50 * 50 * 8u)         /* 20,000 B per 50x50 double block */
#define BLOCK_STRIDE (5u * 4096u)           /* 20,480 B = 5 exact 4 KB pages   */
#define MATRIX_BYTES (30u * 30u * 20480u)   /* 18,432,000 B = 17.58 MiB        */

smmu_map(g, 0x60000000u, MATRIX_BYTES, SMMU_PROT_RW,
         SMMU_MAP_ANON, NULL, NULL, 0);
```

Each block `(br, bc)` lives contiguously at:

```c
va(br, bc) = 0x60000000u + (br * 30u + bc) * 20480u;
```

```
0x60000000 +---------------------------+
           | Block (0,0) : 5 x 4 KB pg |  20,000 B data + 480 B pad (2.4%)
0x60005000 +---------------------------+
           | Block (0,1) : 5 x 4 KB pg |
   ...     |            ...            |  900 blocks = 4,500 x 4 KB pages
0x6118F000 +---------------------------+  (17.58 MiB virtual -> microSD swap)
           | Block (29,29): 5 x 4 KB pg|
0x61194000 +---------------------------+
```

- **Why block-tiling matters:** In naive row-major `double A[1500][1500]`, a
  single row spans `12,000 B` (~3 pages), so fetching one `50 × 50` block would
  touch `50 × 3 = 150` scattered pages (`600 KB` of SD I/O) instead of `5`
  pages (`20 KB`) — a **30× I/O disaster**. With block-tiling, `get_block()`
  and `set_block()` call `smmu_read()` / `smmu_write()` over exactly 5 aligned
  pages with zero cross-block thrashing and zero per-`double` Tier C fault
  overhead.
- **Zero-transpose-matrix row solve & 4-row panel blocking:**
  - `solve_block_rows()` solves `A_kk^T * (row r of M_ik)^T = (row r of A_ik)^T`
    directly on contiguous rows in SRAM, saving 40 KB of transpose buffers.
  - `PANEL_ROWS = 4` computes 4 multiplier blocks `s_M_panel[0..3]` (`80 KB` in
    SRAM) at once so each pivot-row block `A[k][j]` is read from microSD **once
    per 4 rows** (cutting pivot-row SD reads by **4×**).
  - Total static SRAM fits comfortably at **`492.5 KB / 520 KB`** (`160 KB`
    frames + `48 KB` PTEs + `32 KB` 1 GB swap bitmap + `140 KB` solver
    workspaces + `48 KB` vectors + `64.5 KB` code/heap/stack).

### 5.2.3 How the microSD Card Is Used Stage-by-Stage

The solver never calls `sd_read_sectors()` or `sd_write_sectors()` directly for
matrix data — **every single microSD transfer happens transparently inside
`smmu`** as pages move between the `160 KB` SRAM frame pool (`40 × 4 KB` frames
= 8 blocks resident at once) and Partition 2 (1 GB raw swap at LBA
`60,235,776`), flashing the **GP5 LED at ~20 Hz** throughout:

1. **Stage 1 — Streaming Matrix Generation (`4,460` SD writes, `0` SD reads, `19.96 s`):**
   - `smmu_map(..., SMMU_MAP_ANON)` allocates `0` frames up front.
   - As `generate_system()` writes blocks `0..7` (40 pages), `smmu` zero-fills
     all 40 SRAM frames with zero SD traffic.
   - From block `8` through block `899` (`4,460` remaining pages), every new
     page evicts the oldest dirty frame via the clock algorithm: `smmu` pops
     the next sequential slot from `G.swap_hand` (`slots 0..4459`) and writes
     the 4 KB page to microSD Partition 2 in one multi-block `CMD25` transfer
     (~2.3 ms).
   - At the end of Stage 1, 8 blocks (`40` pages) remain hot in SRAM and 892
     blocks (`4,460` pages = `17.42 MiB`) reside cleanly on the microSD card.
2. **Stage 2 — Blocked Elimination & Back-Substitution (`58,895` SD reads, `42,810` SD writes, `1,042.4 s`):**
   - For each pivot step `k = 0..28`:
     - `get_block(k, k)` faults `A[k][k]` (5 pages) in from its SD swap slot
       via `CMD18` (5 × ~2.1 ms ≈ 10.5 ms), LU-decomposes `A[k][k]^T` in SRAM.
     - For each 4-row panel `i0..i0+3`: `get_block(i, k)` brings in the 4
       sub-diagonal blocks (`20` pages), computes `s_M_panel[0..3]` in SRAM,
       and updates `s_b` in SRAM.
     - Sweeping `j = k+1..29`: `get_block(k, j)` reads pivot-row block `A[k][j]`
       once (5 pages) and holds it in `s_Akj`; then for each row `p = 0..3`,
       `get_block(i0+p, j)` faults `A[i][j]` in from SD, `mat_mul_sub()` runs
       125,000 `double` multiply-adds purely in SRAM, and `set_block(i0+p, j)`
       marks those 5 frames dirty (which `smmu` writes back to their existing
       SD swap slots via `CMD25` as later blocks evict them).
   - During **block back-substitution** (`i = 29` down to `0`), each upper
     block `A[i][j]` is read once from microSD (`CMD18`, clean frames drop with
     zero writes) to solve for `s_x[0..1499]`.
   - **Time breakdown (CPU vs microSD I/O):**
     - `58,895` 4 KB reads × `2.1 ms` ≈ `123.7 s` + `42,810` 4 KB writes ×
       `2.3 ms` ≈ `98.5 s` = **`~222 s` of microSD I/O (`21.3%`)**.
     - `2.25 GFLOPs` of software-emulated IEEE-754 `double` math on a single
       250 MHz Cortex-M33 core = **`~820 s` of CPU compute (`78.7%`)**.
     - Thanks to block-tiling + 4-row panel blocking, even over a 25 MHz SPI1
       microSD card the `1500 × 1500` `double` solver is **nearly 80%
       CPU-bound, not disk-bound**!
3. **Stage 3 — Verification (`0` SD I/O, `4.52 s`):**
   - `smmu_unmap()` frees all 40 SRAM frames and all 4,500 swap slots cleanly.
   - `verify_solution()` checks `s_x` against `s_x_true` in SRAM and regenerates
     `A` on the fly via `offdiag_val(r, c)` to compute `||A * x - b_orig||_inf`.
4. **Stage 4 — Persistent Solution Save (`SMMU_MAP_BACKEND` + `smmu_sync()`):**
   - Maps the top **32 KB** of Partition 2 (`swap_lba + (swap_bytes - 32 KB) / 512`)
     via `SMMU_MAP_BACKEND`, writes `saved_sol_hdr_t` (`magic = "MATD"`, `N`,
     `B`, `solve_count`, `solve_ms`, `max_err`, `rel_res`) at offset `0` and
     the full solved `double s_x[1500]` (12 KB) at offset `4096`, calls
     `smmu_sync()`, unmaps, remaps cold read-only from the SD card, and verifies
     the persisted solution survived the round-trip to disk.

### 5.2.4 Measured Hardware Results (`N = 300` vs `N = 1500`)

Measured on Waveshare RP2350-PiZero (**250 MHz**, **25.0 MHz SPI1**, **160 KB
SRAM frames**, **1 GB microSD swap**):

| Metric | `N = 300, B = 50` (sanity) | **`N = 1500, B = 50` (full out-of-core)** |
| --- | ---: | ---: |
| Matrix size (block-tiled `double`) | 720 KB (36 blocks) | **18,000 KB / 17.58 MiB** (900 blocks) |
| Floating-point work (`2/3 N^3` soft-FP `double`) | 18 MFLOPs | **2.25 GFLOPs** (8,555 `50×50` block MMs) |
| Stage 1: Matrix generation | 0.551 s (140 swap-outs) | **19.960 s** (4,460 swap-outs) |
| Stage 2: Blocked elimination + back-sub | **8.332 s** | **1,042.377 s (17m 22.4s)** |
| Stage 3: Residual & error verification | 0.182 s | **4.522 s** |
| Total microSD 4 KB page transfers | 535 rd / 450 wr (3.85 MiB) | **58,895 rd / 47,270 wr (414.7 MiB)** |
| SD I/O errors / leaked SRAM frames | **0 err / 0 leaked** | **0 err / 0 leaked** (40/40 free) |
| `Max |x - x_true|` | `3.553e-15` | **`5.995e-15`** |
| `Sum |x - x_true|` | `1.385e-13` | **`1.206e-12`** |
| Relative residual `||A*x - b||_inf / ||b||_inf` | `2.365e-15` | **`4.035e-15`** |
| Stage 4: Persistent `x[N]` saved & verified | **PASS** | **PASS** |
| Result | **PASS** | **PASS** |

*Build & run commands:*

```sh
cd tests/rp2350-pizero-sdmat
make MAT_N=300  && ./run.sh build-n300-250000/smmu-sdmat.elf   # ~8.3 s sanity
make MAT_N=1500 && ./run.sh build-n1500-250000/smmu-sdmat.elf  # ~17.4 min full 17.58 MiB
```

## 5.3 Dual-Core µOS++ IIIe SMP + `smmu` Solver (`tests/rp2350-pizero-smp-sdmat/`): `double` vs Hardware-FPU `float`

`tests/rp2350-pizero-smp-sdmat/` runs the full **`1500 × 1500`** out-of-core
blocked linear solver across **both Cortex-M33 cores** under the real
**µOS++ IIIe SMP RTOS** (`OS_NCPU=2`, `OS_USE_SMP_SCHEDULER=1`) with
microSD-backed `smmu`, supporting both **IEEE-754 `double`** (`MAT_FLOAT=0`,
default) and **single-precision hardware-FPU `float`** (`MAT_FLOAT=1`):

- **µOS++ IIIe SMP + `smmu` integration architecture:**
  - **Core 1 bring-up & per-core MPU:** `os_main()` launches Core 1 via
    `multicore::launch_core1(port_smp_secondary_start, port_core1_stack_top())`
    and enables inter-core IPIs (`port_smp_core0_ipi_enable()`). Two µOS++
    threads (`solver_c0`, `solver_c1`) are pinned via `cpu_affinity(1u << c)`
    before Core 1 installs its own Cortex-M33 MPU trap window
    (`smmu_mpu_install()`) and enables DWT `CYCCNT`.
  - **Hardware SIO spinlock hierarchy (no deadlocks, no TLB shootdowns):**
    RP2350 SIO spinlock `0` = µOS++ kernel lock, `1` = UART0 console,
    `2`/`3` = dual-core step barriers, `31` = `smmu` global lock (always taken
    last). Because `smmu` caches no translations across cores, a live
    **dual-core Tier C coherence test** (Core 0 writes, Core 1 reads/modifies
    through `0x60xxxxxx`, Core 0 verifies) passes with zero IPIs.
  - **Fault chaining & SRAM hot code:** `rtos-smmu-glue.cpp` lets
    `smmu-fault-m33.S` own `MemManage_Handler` and `HardFault_Handler` and
    chains non-window faults to `fault_report()`. The Flash-XIP linker script
    `smp-sdmat.ld` places the BLAS-3 inner kernels (`mat_mul_sub`, `lu_factor`,
    `solve_block_rows`), `.psram_ram`, and `*libgcc.a:(.text*)` (~3.1 KB
    soft-FP `double` helpers) into SRAM so Core 0 and Core 1 never contend on
    the XIP Flash cache.
  - **Automatic startup SD swap cleanup:** Both `rp2350-pizero-sdmat` and
    `rp2350-pizero-smp-sdmat` call `sd_clean_swap(&sd)` on boot (zeroing the
    first and last 64 KB of Partition 2) so every run begins with a clean swap
    and persistent region.

### Why `double` Uses Soft-FP While `float` Uses the Hardware FPU (`FPv5-SP-D16`)

The Arm Cortex-M33 on the RP2350 implements the **`FPv5-SP-D16`** floating-point
unit — **single-precision (32-bit `float`) hardware FPU only**. There are no
64-bit `double` FPU instructions in silicon:

- **`MAT_FLOAT=0` (`double`, 64-bit):** GCC emits calls to `libgcc` software
  routines (`__aeabi_dmul`, `__aeabi_dadd`, `__aeabi_ddiv`) taking ~40–100
  cycles per operation. Each `50 × 50` block is `20,000 B` (`5 × 4 KB` pages;
  total matrix **`17.58 MiB`**).
- **`MAT_FLOAT=1` (`float`, 32-bit):** GCC compiles `mat_mul_sub()` directly to
  single-cycle pipelined hardware **`vfms.f32`** (fused multiply-subtract)
  instructions! Moreover, each `50 × 50` block shrinks to `10,000 B` (`3 × 4 KB`
  pages; total matrix **`10.55 MiB`**, still larger than 8 MB PSRAM!), freeing
  enough SRAM to enlarge the `smmu` frame pool from `128 KB` to **`208 KB`
  (52 frames)** and double the per-core panel width from `2` to **`4` rows/core**
  (8 rows updated per pivot block read).

### 3-Way Hardware Comparison (`N = 1500, B = 50`, Pi-Zero RP2350B @ 250 MHz, 25 MHz SPI1)

| Metric | 1-Core Bare-Metal `double` (`sdmat`) | 2-Core µOS++ SMP `double` (`MAT_FLOAT=0`) | **2-Core µOS++ SMP `float` hw-FPU (`MAT_FLOAT=1`)** |
| --- | ---: | ---: | ---: |
| Precision & FPU path | IEEE-754 `double` (soft-FP) | IEEE-754 `double` (soft-FP in SRAM) | **IEEE-754 `float` (hw `vfms.f32`)** |
| Matrix size (block-tiled) | 18,000 KB (`17.58 MiB`, 5 pg/blk) | 18,000 KB (`17.58 MiB`, 5 pg/blk) | **10,800 KB (`10.55 MiB`, 3 pg/blk)** |
| SRAM frame pool / panel | `160 KB` (40 fr) / 4 rows | `128 KB` (32 fr) / 2 rows/core | **`208 KB` (52 fr) / 4 rows/core** |
| Stage 1: Matrix generation | 19.960 s (4,460 swap-outs) | 16.096 s (4,468 swap-outs) | **10.069 s** (2,648 swap-outs) |
| Stage 2: Blocked solve time | 1,042.377 s (17m 22.4s) | **586.905 s (9m 46.9s)** | **151.649 s (2m 31.6s)** |
| **Speedup vs 1-core `double`** | `1.00×` | **`1.78×`** | **`6.87×`** (`3.87×` vs 2-core `double`) |
| Core 0 / Core 1 block MMs | 8,555 / — | `4,488` / `4,067` (Tier C `ok`) | **`4,744` / `3,811`** (Tier C `ok`) |
| Stage 3: Verify time | 4.522 s | 4.765 s | **3.140 s** |
| Total microSD 4 KB transfers | 58,895 rd / 47,270 wr (`414.7 MiB`) | 59,345 rd / 47,271 wr (`416.5 MiB`) | **32,498 rd / 28,333 wr (`237.6 MiB`)** |
| Bottleneck split (CPU / SD) | ~79% CPU / ~21% SD | ~62% CPU / ~38% SD | **~16% CPU (~24 s) / ~84% SD (~127 s)** |
| `Max |x - x_true|` | `5.995e-15` | **`5.995e-15`** | **`3.934e-06`** |
| Rel residual `||A*x-b||/||b||` | `4.035e-15` | **`4.035e-15`** | **`1.976e-06`** |
| SD errors / leaked frames | **0 / 0** (40/40 free) | **0 / 0** (32/32 free) | **0 / 0** (52/52 free) |
| Persistent `x[1500]` & result | **PASS** | **PASS** | **PASS** |

*Key insight:* Moving from 1-core to 2-core µOS++ IIIe SMP speeds up `double`
by **`1.78×`** (nearly `2.0×` on CPU compute, capped only by the shared 25 MHz
SPI1 bus). Switching to hardware-FPU `float` (`MAT_FLOAT=1`) drops CPU compute
from ~365 s down to **~24 s** (~94 MFLOP/s effective across both cores) and
cuts SD traffic by 43%, completing the entire `1500 × 1500` out-of-core solve
in **2 minutes 31.6 seconds** — flipping the workload from CPU-bound to **84%
SPI1 microSD-bound**!

*Build & run commands:*

```sh
cd tests/rp2350-pizero-smp-sdmat
# 2-core µOS++ SMP double (17.58 MiB, ~9m 47s @ 250 MHz):
make MAT_N=1500 MAT_FLOAT=0 && ./run.sh build-f64-n1500-250000/smmu-smp-sdmat.elf

# 2-core µOS++ SMP float hardware-FPU (10.55 MiB, ~2m 32s @ 250 MHz):
make MAT_N=1500 MAT_FLOAT=1 && ./run.sh build-f32-n1500-250000/smmu-smp-sdmat.elf
```

# 6. Building, Configuring, Running & Troubleshooting

## 6.0 Build-Time Configuration Options (`make VAR=VALUE`)

Every hardware parameter can be configured at build time before compiling —
each `(clock, size)` combination builds into its own isolated `build-*`
directory so 150 MHz and 250 MHz ELFs coexist cleanly without `make clean`:

| Variable | Suites | Default | Allowed Values & Effect |
| --- | --- | :---: | --- |
| `SYS_KHZ` | `sdswap`, `sdmat`, `smp-sdmat` | `150000` (`sdswap`) / `250000` (`sdmat`, `smp-sdmat`) | `150000` (150 MHz @ 1.10 V, official spec), `250000` (250 MHz @ 1.25 V, experimental overclock), `200000` (1.20 V), `120000`, `100000`, `48000` (1.10 V). Auto-scales core VREG, Flash QMI M0 divider, PSRAM QMI M1 `CLKDIV`, UART0 `115200` baud, and SPI1 prescaler. |
| `SD_SPI_MHZ` | `sdswap`, `sdmat`, `smp-sdmat` | `25` | SPI1 data-phase clock in MHz (e.g., `25`, `15`, `12`). Lower to `12` for legacy cards or breadboard jumpers. |
| `FRAMES_KB` | `sdswap`, `sdmat`, `smp-sdmat` | `160` (`sdswap`/`sdmat`), `128` (`f64`) / `208` (`f32`) in `smp-sdmat` | Physical SRAM page-frame pool in KB (must leave headroom inside 520 KB SRAM). |
| `PAGE_SHIFT` | `sdswap` | `12` | Fixed at `12` (4 KB pages = 8 × 512 B SD sectors). |
| `MAT_N` | `sdmat`, `smp-sdmat` | `1500` | Matrix dimension `N` (`N × N`, must be divisible by `MAT_B`; e.g., `300`, `600`, `1000`, `1500`). |
| `MAT_B` | `sdmat`, `smp-sdmat` | `50` | Block dimension `B` (`50 × 50` `double` = 5 pages; `50 × 50` `float` = 3 pages). |
| `MAT_FLOAT` | `smp-sdmat` | `0` | `0` = 64-bit IEEE-754 `double` (soft-FP, `17.58 MiB`, ~`1e-15` accuracy); `1` = 32-bit IEEE-754 `float` (hardware `FPv5-SP-D16` `vfms.f32`, `10.55 MiB`, ~`1e-6` accuracy, `3.87×` faster). |
| `EXTRA_DEFS` | `sdswap`, `sdmat`, `smp-sdmat` | *(empty)* | Extra compiler `-D` flags (e.g., `-DPICO2_UART_TX_PIN=12 -DPICO2_UART_RX_PIN=13`). |
| `CROSS` | `sdswap`, `sdmat`, `smp-sdmat` | `arm-none-eabi-` | Toolchain prefix (or prepend toolchain `bin/` to `PATH`). |
| `UOS_ROOT` / `UOS_TESTS` / `UOS_BUILD` | `sdswap`, `sdmat`, `smp-sdmat` | *(repo path)* | Paths to the µOS++ repository (`UOS_ROOT` in `smp-sdmat`), `cortexm-pico2` board sources, and RP2350 CMSIS device headers. |
| `TIMEOUT` / `OPENOCD` | `run.sh` | `600` (`sdswap`) / `1800` (`sdmat`, `smp-sdmat`) | Wall-clock timeout in seconds and OpenOCD binary path for `./run.sh`. |

**Building & running 150 MHz and 250 MHz versions:**

```sh
# 1. Format the 32 GB microSD card on your Linux host (once):
sudo ./tests/rp2350-pizero-sdswap/format-sdcard.sh /dev/sdj

# 2. Insert the microSD card into the Waveshare RP2350-PiZero TF slot
#    and connect the XV-Link CMSIS-DAP probe (and UART0 on GPIO0 @ 115200 8N1).

# 3a. SD-Swap verification & benchmark suite (150 MHz official vs 250 MHz overclock):
#     (Note: bare `./run.sh` defaults to build-p12-250000/smmu-sdswap.elf, so pass
#      the ELF path explicitly when running the 150 MHz build.)
cd tests/rp2350-pizero-sdswap
make                                         # -> build-p12-150000/smmu-sdswap.elf
./run.sh build-p12-150000/smmu-sdswap.elf

make SYS_KHZ=250000                          # -> build-p12-250000/smmu-sdswap.elf
./run.sh build-p12-250000/smmu-sdswap.elf

# Optional slower SPI1 clock (e.g. 12 MHz) or larger SRAM frame pool (176 KB):
make SYS_KHZ=150000 SD_SPI_MHZ=12 FRAMES_KB=176

# 3b. Blocked 1500x1500 double linear solver (150 MHz vs 250 MHz, or quick 300x300):
cd ../rp2350-pizero-sdmat
make SYS_KHZ=150000 MAT_N=1500               # -> build-n1500-150000/smmu-sdmat.elf
./run.sh build-n1500-150000/smmu-sdmat.elf

make SYS_KHZ=250000 MAT_N=1500               # -> build-n1500-250000/smmu-sdmat.elf
./run.sh build-n1500-250000/smmu-sdmat.elf

make SYS_KHZ=250000 MAT_N=300                # -> build-n300-250000/smmu-sdmat.elf (~8.3 s)
./run.sh build-n300-250000/smmu-sdmat.elf

# 3c. Dual-core µOS++ IIIe SMP 1500x1500 solver (double soft-FP vs float hw-FPU):
cd ../rp2350-pizero-smp-sdmat
make SYS_KHZ=250000 MAT_N=1500 MAT_FLOAT=0   # -> build-f64-n1500-250000/smmu-smp-sdmat.elf
./run.sh build-f64-n1500-250000/smmu-smp-sdmat.elf

make SYS_KHZ=250000 MAT_N=1500 MAT_FLOAT=1   # -> build-f32-n1500-250000/smmu-smp-sdmat.elf
./run.sh build-f32-n1500-250000/smmu-smp-sdmat.elf

make SYS_KHZ=150000 MAT_N=1500 MAT_FLOAT=1   # -> build-f32-n1500-150000/smmu-smp-sdmat.elf
./run.sh build-f32-n1500-150000/smmu-smp-sdmat.elf
```

## 6.1 Cleaning / Resetting the SD-Card Swap Partition

- **Automatic startup cleanup in matrix apps:** Both `tests/rp2350-pizero-sdmat`
  and `tests/rp2350-pizero-smp-sdmat` automatically call `sd_clean_swap(&sd)`
  (in `tests/rp2350-pizero-sdswap/sdcard.cpp`) right after `sd_init()`, zeroing
  the first 64 KB and last 64 KB of Partition 2 (~70 ms) so every new app run
  starts with a clean swap & persistent region.
- **Normal volatile swap (`SMMU_MAP_ANON` / `cfg.swap`):** On every boot,
  `smmu_init()` clears `swap_bitmap` in SRAM, and at runtime `smmu_unmap()`
  frees slots immediately. Old bytes left on Partition 2 are never read — new
  anonymous pages start zero-filled in SRAM and simply overwrite their slot on
  eviction.
- **When manual cleaning is useful:** to reset persistent `SMMU_MAP_BACKEND`
  data (such as `boot_count` in `sdswap`), or to securely erase sensitive swap
  data before reusing/sharing the card.

**Option A — Fast reset on Linux host (`< 0.1 s`, minimal flash wear):**
Zeroes the first 1 MiB and last 1 MiB (persistent headers) of Partition 2
without touching FAT32 Partition 1:

```sh
lsblk /dev/sdj   # verify sdj2 is your 1024 MiB swap partition
sudo dd if=/dev/zero of=/dev/sdj2 bs=4096 count=256 status=none
sudo dd if=/dev/zero of=/dev/sdj2 bs=4096 seek=$((262144 - 256)) count=256 status=none
sync
```

**Option B — Full 1 GB wipe on Linux host (secure erase):**

```sh
# Fast flash-friendly discard (if your USB reader supports TRIM/discard):
sudo blkdiscard /dev/sdj2

# Or full zero-fill of all 1,024 MiB (~1–2 min):
sudo dd if=/dev/zero of=/dev/sdj2 bs=1M status=progress
sync
```

**Option C — Directly on the RP2350 board in C (`~2.3 ms`):**

```c
/* Reset a persistent SMMU_MAP_BACKEND region by zeroing its 4 KB header page: */
static const uint8_t zero_page[4096] = { 0 };
sd_write_sectors(persist_lba, 8, zero_page); /* 8 x 512 B = 4 KB */

/* Or free all anonymous swap slots at runtime with zero SD writes: */
smmu_unmap(space, va, size);
```

**Troubleshooting:**

- **`sd_init failed (-10 / -11 / -12)`:** Card is not seated in the TF slot, or
  is a legacy non-v2.0 SDSC card. Try lowering SPI clock with
  `make clean all SD_SPI_MHZ=12` if testing on a long breadboard jumper setup.
- **`no MBR type 0x82 swap partition found`:** Re-run
  `sudo ./format-sdcard.sh /dev/sdX` so Partition 2 has MBR type `0x82` and
  size `>= 16 MiB`.
- **No output on UART0 (`GPIO 0`):** Ensure `-DPICO2_PSRAM_CS_PIN=47` is
  present in `Makefile`; omitting it causes `psram.cpp` to default PSRAM CS to
  `GPIO 0`, overwriting `UART0_TX`.

**Companion documentation:**

- `docs/SOFTWARE-MMU.md` — Core `smmu` architecture, instruction emulator, and micro-benchmarks.
- `docs/RP2350-PIZERO-APP.md` — 8 MB PSRAM swap real-application suite on Pi-Zero RP2350B (`tests/rp2350-pizero-app/`).
- `docs/PICO2-STANDARD-APP.md` — No-PSRAM (`swap = NULL`) real-application suite on a stock Raspberry Pi Pico 2 (`tests/rp2350-pico2-app/`).
- `docs/TLB-SMMU.md` — Standalone `libtlb_smmu.a` (256 MB 2-level page tables, ASID Soft-TLB, POSIX SHM), `RP2350-UnixLite`, heterogeneous ARM Cortex-M33 + Hazard3 RISC-V mode, and the ARM / RISC-V root choice (`tlb_smmu/`).
