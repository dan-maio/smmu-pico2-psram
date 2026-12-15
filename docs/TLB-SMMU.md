---
title: "libtlb_smmu.a — Linux-Style Software MMU, ASID Soft-TLB & Heterogeneous ARM/RISC-V OS"
subtitle: "2-level demand page tables, 32-entry per-core Software TLB, POSIX mmap/vmalloc/SHM, µOS++ IIIe SMP, and auto-switching ARM Cortex-M33 + Hazard3 RISC-V on RP2350"
date: "15 December 2026"
---

# 1. Overview & Motivation

`tlb_smmu/` packages the Cortex-M33 software MMU into a standalone, reusable
static archive (**`libtlb_smmu.a`**) that mirrors a real Linux / Arm hardware
MMU programming model on dual-core **RP2350 + µOS++ IIIe SMP**:

- **2-Level Demand Page Tables (`L1 → L2`):** Breaks the flat page-table SRAM
  barrier (`64 KB` SRAM for a single 32 MB space) by using a compact **`1 KB`
  L1 directory** (`256 × 4 B`) covering a **256 MB virtual address window**
  (`0x60000000`–`0x6FFFFFFF`: **255 MB private** per thread/process + **1 MB
  global POSIX named SHM IPC** at `0x6FF00000`–`0x6FFFFFFF`), lazily
  allocating **`2 KB` L2 page tables** (`256 × 8 B` PTEs = 1 MB each) on first
  touch from a shared pool (placed automatically in external PSRAM — `0 B` of
  SRAM L2 overhead — or in SRAM).
- **Per-Core 32-Entry 2-Way Set-Associative ASID Software TLB:** Replaces the
  original 1-entry translation cache with a **`16 sets × 2 ways = 32 entries`**
  per-core SRAM Software TLB tagged with a **16-bit ASID + 16-bit VPN**.
  Context switches between µOS++ IIIe SMP threads **never flush the TLB**, and
  multi-page working sets hit in **~2.12 µs @ 250 MHz (`2.13×` faster than a
  1-entry cache)**.
- **Zero-IPI Cross-Core SMP TLB Shootdown:** Because all page-table mutations
  (`tlb_unmap`, `tlb_mprotect`, clock eviction) hold RP2350 hardware SIO
  spinlock `31`, targeted cross-core invalidation clears stale entries in both
  Core 0 and Core 1 TLBs directly in shared SRAM with zero inter-processor
  interrupts.
- **Linux / POSIX Virtual Memory & IPC API (`tlb_smmu/posix.h`):** Full VMA
  virtual-range allocator providing `tlb_mmap()`, `tlb_munmap()`,
  `tlb_mprotect()`, `tlb_msync()`, `tlb_madvise()` (`WILLNEED` / `DONTNEED`),
  `tlb_vmalloc()` / `tlb_vfree()` (with automatic trailing 4 KB guard pages),
  and **POSIX named shared memory IPC** (`tlb_shm_open()`, `tlb_shm_close()`,
  `tlb_shm_unlink()`, `tlb_shm_stat()`, `tlb_shm_list()`).
- **One-Call µOS++ IIIe SMP & Cross-ISA ARM/RISC-V Integration (`tlb_smmu/uos_smp.h`):**
  `tlb_uos_smp_launch_core1()`, `tlb_uos_smp_relaunch_core1_arm()`,
  `tlb_uos_smp_init()` (PSRAM or 1 GB microSD swap with automatic startup swap
  cleanup), `tlb_uos_bind_thread()`, and `tlb_space_access()` /
  `tlb_space_amo()` — letting both Arm Cortex-M33 and Hazard3 RISC-V share
  virtual memory, microSD swap, and coherent `0x6FF00000` POSIX SHM with **zero
  changes to the µOS++ context switch**.

## 1.1 Plain-English Guide: How All the Pieces Fit Together

If you have never written an OS kernel or hardware MMU driver, here is what
`libtlb_smmu.a` does in plain English — and why each piece exists.

### 1. The Core Trick: An Invisible Tripwire Over 256 MB of "Fake" Addresses

The RP2350 microcontroller only has **520 KB of real SRAM** and **no hardware
MMU**. Normally, if you write `static double A[1500][1500];` (`18 MB`) the
linker refuses to build your program, and if you call `new float[4000000]`
(`16 MB`) it immediately fails with out-of-memory.

At boot, `libtlb_smmu.a` picks a 256 MB range of unused CPU addresses where no
real memory chip exists (`0x60000000`–`0x6FFFFFFF`) and programs two
overlapping Cortex-M33 MPU regions over it. On ARMv8-M, overlapping regions act
as an **invisible tripwire**: *every* read or write to `0x6xxxxxxx` stops the
CPU and jumps into `libtlb_smmu.a`'s `MemManage` handler. Inside that handler:

1. `libtlb_smmu.a` inspects the instruction your code was trying to execute
   (for example, `vstr s0, [r1]` or `ldr r0, [r2]`).
2. It looks up which **4 KB page** contains that virtual address.
3. If that page is not currently in our small `128 KB` SRAM cache (`32` page
   frames), it quietly fetches the page from **Flash**, **PSRAM**, or the
   **1 GB microSD swap partition** (evicting an older unused page to the SD
   card first if all 32 SRAM frames are full).
4. It performs the exact load/store on the real SRAM byte and returns to the
   very next instruction in your C/C++ code.

To your C/C++ program, `0x60000000`–`0x6FFFFFFF` looks and behaves like **256 MB
of ordinary RAM** backed by up to **1 GB of swap storage**.

### 2. Why 2-Level Page Tables? (The Book Index Analogy)

To remember where each 4 KB page lives (in SRAM, in Flash, or in slot #14,209
on the microSD card), an MMU keeps a **page table** — one 8-byte entry per
4 KB page.

- **Old flat (1-level) table problem:** A 256 MB window has `65,536` pages. A
  single flat array of `65,536 × 8 B` would need **`512 KB` of SRAM** — almost
  the entire chip, leaving zero room for your program!
- **2-level table solution (like Linux & Arm Cortex-A):** Split the page table
  into a tiny **Table of Contents (`L1`, 1 KB per space)** with 256 chapters
  (each chapter = `1 MB`), plus small **2 KB chapter sheets (`L2`, 256 pages
  each)** that are **only created when you actually touch a chapter**:
  - When you call `tlb_mmap(NULL, 192 MB, ...)` or `new float[4M]`, **0 chapter
    sheets** and **0 SRAM frames** are allocated — the call finishes in a few
    microseconds!
  - Touching only the first and last element of a 192 MB sparse array allocates
    just **3–4 chapter sheets (`6–8 KB`)** instead of `512 KB`.
  - Better yet, `libtlb_smmu.a` places the `L2` chapter-sheet pool in external
    **PSRAM** (`512 KB` = full 256 MB capacity), costing **`0 bytes` of SRAM**!

### 3. What Is the Software TLB? (The Sticky-Note Bookmark Analogy)

Looking up a page through the 2-level table (`L1` in SRAM → `L2` in PSRAM →
page entry) on every single memory access takes ~990 CPU cycles (~4 µs).

A real hardware CPU avoids repeating that walk by keeping a tiny fast lookup
cache called a **TLB (Translation Lookaside Buffer)**. In `libtlb_smmu.a`, we
build a **Software TLB** right in zero-wait-state SRAM:

- **32 sticky-note bookmarks per CPU core** (`16 sets × 2 ways = 32` entries
  for Core 0 and `32` separate entries for Core 1).
- Each sticky note remembers: *"For thread space **ASID**, virtual page **VPN**
  lives right now at SRAM address **0x20014000** with permissions **RW**."*
- **Why 32 entries beats 1 entry:** Suppose your code reads from 16 different
  arrays or matrix rows in a loop. A 1-entry cache throws away its single
  bookmark on *every* read (`0%` hits, `1,132` cycles / `4.52 µs`). Our
  32-entry 2-way Software TLB keeps all 16 pages bookmarked simultaneously
  (**`99.9%` hits**, `531` cycles / **`2.12 µs`** — **`2.13×` faster**!).
- **Why ASID tags matter on µOS++ IIIe SMP:** Each private address space gets a
  unique **ASID** ("name tag", e.g. `proc-A = 1`, `proc-B = 2`). When µOS++
  context-switches between `proc-A` and `proc-B`, the CPU does **not** wipe the
  TLB — both threads' sticky notes coexist safely because their tags differ.

### 4. What Is Cross-Core SMP TLB Shootdown? (Two Cores Sharing a Whiteboard)

Suppose Core 1 reads and writes a shared page, so Core 1 now holds a sticky
note saying *"Page X = Read/Write"*. A moment later, Core 0 calls
`tlb_mprotect(Page X, READ_ONLY)` to freeze that page.

If Core 1 kept using its old sticky note, Core 1 would illegally write to a
read-only page! On a big Linux server (where each CPU's hardware TLB is private
inside its silicon), Core 0 has to send an inter-processor interrupt (IPI) to
pause Core 1 and ask it to flush its TLB ("TLB shootdown").

In `libtlb_smmu.a`, **both cores' Software TLBs live in shared SRAM** and every
page-table change holds RP2350 hardware **SIO spinlock `31`**. So Core 0 simply
reaches over and erases Page X's sticky note from **both Core 0's and Core 1's
TLBs directly** in a few nanoseconds — zero IPIs, zero stale permissions, and
instant cross-core coherence (verified in Stage 4B).

### 5. How the Linker Script (`demo.ld`) Works in Plain English

Normally, an embedded linker script only defines two memory chips: `FLASH`
(`16 MB` at `0x10000000`) and `RAM` (`520 KB` at `0x20000000`). If you declare
an 18 MB global array in C/C++, the linker immediately aborts because
`18 MB > 520 KB`.

In `demo.ld`, we teach the linker about a **third memory region**:
`VRAM (rw) : ORIGIN = 0x60000000, LENGTH = 256M`, and give it two sections:

1. **`.vram_bss (NOLOAD)` — tagged in C/C++ with `TLB_VRAM_BSS`:**
   - Think of it as *"giant zero-initialized global arrays."*
   - `(NOLOAD)` tells OpenOCD and the Flash programmer *"do NOT write 18 MB of
     zeros into the Flash chip!"* And because it sits outside normal
     `__bss_start__..__bss_end__`, startup code `boot.S` does not try to clear
     it before the MMU is turned on.
   - As soon as `tlb_uos_smp_init()` starts, it reads the linker's boundary
     markers `__vram_bss_start__` and `__vram_bss_end__` and maps that exact
     range as demand-zero virtual memory. You can immediately write
     `g_vram_matrix[1499][1499] = 3.14;` just like an ordinary C++ array!
2. **`.vram_data` (`> VRAM AT> FLASH`) — tagged with `TLB_VRAM_DATA`:**
   - Think of it as *"initialized tables/assets that start in Flash, but can be
     edited in RAM without modifying Flash."*
   - `> VRAM AT> FLASH` tells the linker two different addresses:
     - **LMA (`AT> FLASH`, `__vram_data_load__`):** where the initial bytes are
       flashed permanently inside the 16 MB QSPI Flash chip.
     - **VMA (`> VRAM`, `0x60000000`):** the virtual address your C/C++ code
       uses to access the array.
   - At boot, `tlb_uos_smp_init()` maps `.vram_data` as **Copy-on-Write**
     straight from `__vram_data_load__`: untouched pages read from Flash (using
     0 swap slots), and the first write to any page transparently copies that
     4 KB page into an SRAM frame (and swaps it to microSD if evicted) while
     leaving Flash untouched!

### 6. How `malloc`/`free` and C++ `new[]`/`delete[]` Work (The Traffic Cop)

A natural question is: *"Why not just move the entire `.heap` into `VRAM` so
every `malloc()` and `new` uses 256 MB?"*

**Two critical reasons:**
1. **CPU thread stacks cannot live in `VRAM`:** In µOS++ IIIe, calling
   `new thread(...)` without a static stack allocates the thread's stack from
   the default heap. If a Cortex-M33 stack lived at `0x6xxxxxxx`, the CPU would
   trigger a fault *while trying to push the exception frame*, causing an
   unrecoverable hardware lockup.
2. **Small allocations should run at native nanosecond speed:** Tiny RTOS
   structs, mutexes, strings, and DMA buffers are touched constantly and belong
   in real SRAM.

Instead, `libtlb_smmu.a` copies **Linux `glibc`'s `MMAP_THRESHOLD` strategy**
by plugging a small "traffic cop" (`tlb_hybrid_memory_resource`) into µOS++'s
built-in `os::estd::pmr::set_default_resource()` hook (which serves **both** C
`malloc`/`free` and C++ `operator new`/`operator delete`):

```
  malloc(bytes) / new T[N]
         |
         +--> bytes < 8 KB   --> Fast SRAM .heap (0x20xxxxxx, ~ns, stack/DMA-safe)
         |
         +--> bytes >= 8 KB  --> tlb_vmalloc_global() in 256 MB VRAM (0x6xxxxxxx)
                                 - O(1) allocation (~6 us, 0 RAM used until touched)
                                 - Spills automatically to PSRAM / 1 GB microSD swap
                                 - Adds an invisible 4 KB guard page right after the end!

  free(ptr) / delete[] ptr
         |
         +--> ptr in 0x60000000..0x6FFFFFFF --> tlb_vfree(ptr) (frees frames + swap + L2)
         |
         +--> otherwise                     --> SRAM free store
```

### 7. Quick Guide: Which Memory Access Style Should My Code Use?

| Workload | Recommended Style | Speed & Capacity |
| --- | --- | --- |
| Thread stacks, ISRs, DMA buffers, tiny objects (`< 8 KB`) | Normal SRAM variables or `new` / `malloc` `< 8 KB` | Native (~ns), up to ~220 KB free SRAM |
| Huge sparse arrays, lookup tables, databases, `new[]` / `malloc` `>= 8 KB`, `.vram_bss` / `.vram_data` | Ordinary C/C++ pointers (`tensor[i]`, `g_matrix[r][c]`) via **Tier C + Soft-TLB** | ~2.1 µs/access on TLB hit (~2.3 ms on microSD miss), up to **256 MB virtual / 1 GB swap** |
| Heavy math / DSP / image / matrix inner loops over huge VRAM data | **Tier B**: `tlb_pin()` or `tlb_read()` / `tlb_write()` into a small SRAM tile, then compute natively | Full **250 MHz native SRAM & hardware FPU (`vfms.f32`) speed** with zero per-element faults! |

# 2. Library Layout

```
tlb_smmu/
├── Makefile                          # Builds build-<SYS_KHZ>/libtlb_smmu.a
├── include/tlb_smmu/
│   ├── tlb_smmu.h                    # Core 2-level MMU, ASID, Soft-TLB, pin/rw, space_access/amo
│   ├── posix.h                       # tlb_mmap/munmap/mprotect/msync/madvise/vmalloc/shm_*
│   ├── port.h                        # Platform lock, CPU ID, current_space, panic hooks
│   ├── backend.h                     # Built-in Memory/PSRAM & SPI1 microSD backends
│   └── uos_smp.h                     # RP2350 + µOS++ IIIe SMP bring-up & Core 1 ARM relaunch
├── src/
│   ├── tlb_internal.h                # Shared internal globals, Soft-TLB structs & helpers
│   ├── tlb_core.c                    # L1/L2 demand tables, 32-entry Soft-TLB, swap & AMO engine
│   ├── tlb_vma.c                     # VMA allocator & Linux/POSIX mmap/vmalloc API
│   ├── tlb_shm.c                     # 1 MB global POSIX named SHM allocator (@ 0x6FF00000)
│   ├── tlb_emulate.c                 # Full Thumb-2/VFP/atomic emulator + fast TLB path
│   ├── tlb_mpu.c                     # PMSAv8 dual-region 256 MB trap window
│   ├── tlb_fault_m33.S               # MemManage + HardFault assembly veneer
│   ├── backends/
│   │   ├── backend_memory.c          # RAM / 8 MB QSPI PSRAM backend
│   │   └── backend_sdcard.cpp        # 25 MHz SPI1 microSD MBR 0x82 backend (SD-only GP5 LED)
│   └── ports/
│       └── rp2350_uos_smp.cpp        # SIO spinlock 31, Core 1 launch/relaunch, per-thread lookup
├── tests/
│   ├── rp2350-smp-demo/              # 7-stage dual-core hardware suite linking libtlb_smmu.a
│   └── rp2350-unix-lite/             # Native 250 MHz Heterogeneous ARM+RISC-V Unix-Lite OS
│       ├── apps/                     # 8 ARM Thumb-2 PIC apps (HELLO, VMEM, SMPAPP, PROD, CONS, QUIET, CASE, CALC)
│       ├── apps_rv/                  # 5 Hazard3 RV32IMAC PIC apps (H-RV, PROD-RV, CONS-RV, CASE-RV, VMEM-RV)
│       ├── rv_sup/                   # 2,884 B Hazard3 Core 1 supervisor + 0x2007F000 RPC mailbox
│       ├── mux.py / xfer.py          # Dynamic split-screen TUI / Linux PTYs & CRC32 UART file xfer
│       └── shell.sh / test-shell.py  # Build/flash/attach launcher & 26-check UART0 shell suite
```

# 3. Architecture Details

## 3.1 Virtual Address Translation (2-Level L1 → L2 + VMA Demand Paging)

Every virtual address inside the 256 MB window (`0x60000000`–`0x6FFFFFFF`) is
split into three fields:

```
  31       28 27       20 19       12 11         0
  +----------+-----------+-----------+------------+
  | 0x6 base |  L1 (8b)  |  L2 (8b)  | Offset 12b |
  +----------+-----------+-----------+------------+
                  |           |             |
                  v           v             v
           256 x 4 B L1   256 x 8 B L2   4 KB frame
           (1 KB/space)   (2 KB / 1 MB)  (SRAM pool)
```

1. **`tlb_mmap()` is O(1) and uses 0 bytes of L2/SRAM:** Calling
   `tlb_mmap(NULL, 128 MB, TLB_PROT_RW, TLB_MAP_ANON, NULL, 0)` only records a
   VMA (`tlb_vma_t`) inside the address space (`~18 µs`). Neither L2 page
   tables nor physical SRAM frames are allocated yet.
2. **Lazy L2 materialization on first fault:** When code touches an address in
   a new 1 MB L1 region, `tlb_touch_l()` consults the VMA, allocates **one**
   2 KB L2 table from `cfg.l2_pool`, populates only that single 8-byte PTE, and
   faults in one 4 KB SRAM frame.
3. **Automatic L2 reclamation:** `tlb_munmap()` tracks valid PTE counts per L1
   slot (`l1_valid[256]`) and immediately returns empty L2 tables to the pool.
4. **Zero-SRAM pooled L2 tables (`255 MB` private + `1 MB` SHM):** Passing
   `cfg.l2_pool = NULL` to `tlb_uos_smp_init()` automatically places
   `kPsramL2Tables = 256` L2 tables (`256 × 2 KB = 512 KB`) in cached external
   PSRAM (`0x11000000`) — **0 bytes of SRAM** spent on L2 tables, pooled across
   all active spaces (`256 MB` of concurrently touched 1 MB L1 regions;
   configurable up to `TLB_MAX_L2_TABLES = 1024` = `2 MB` PSRAM = `1 GB` via
   `cfg.nl2_tables`). Within the 256 MB window, `find_free_va_l()` reserves
   `0x60000000`–`0x6FEFFFFF` (**255 MB**) for per-process private mappings and
   `0x6FF00000`–`0x6FFFFFFF` (**1 MB**, 1 L2 table in `ASID 0`) for global
   POSIX named shared memory (`tlb_shm.c`).

## 3.2 Per-Core 32-Entry 2-Way ASID Software TLB & SMP Shootdown

Each CPU core owns a dedicated SRAM Software TLB (`G.tlb[cpu][16][2]`,
`2 × 16 × 44 B = 1,408 B` / `~1.4 KB` for both cores combined):

- **Tagging:** `tag = (lookup_asid << 16) | vpn`, with `owner_asid` recorded
  separately (`0` for global shared pages, `1..65534` for private thread
  spaces).
- **Set index & replacement:** `set = (vpn ^ (vpn >> 4) ^ lookup_asid) & 15`,
  2 ways per set with 1-bit pseudo-LRU — immune to power-of-2 stride aliasing
  (64 KB, 512 KB, 1 MB strides).
- **Zero-flush thread switches:** Each `tlb_space_t` gets a unique 16-bit ASID.
  When µOS++ IIIe SMP switches threads on Core 0 or Core 1, hot TLB entries for
  both threads coexist side-by-side without flushing.
- **Fast path (`fast_tlb_l` in `tlb_emulate.c`):** Single-register 16/32-bit
  loads and stores probe the 2 ways inline in SRAM (~10 instructions) and
  complete the access directly without walking L1 → L2 page tables.
- **Copy-on-Write via TLB permissions:** Just like hardware MMUs, CoW pages are
  inserted into the TLB with `TLB_PROT_READ` only; reads hit the fast path
  while the first write misses, breaks CoW in `tlb_touch_l()`, and refills with
  `TLB_PROT_RW`.
- **Cross-core SMP shootdown (`tlb_shootdown_page_l`):** Under SIO spinlock
  `31`, `tlb_mprotect()`, `tlb_unmap()`, and clock eviction invalidate the
  exact `(asid, vpn)` slot across all cores' TLBs immediately (4 tag checks for
  private pages, or 64 tag checks for global pages) — no IPI required.

## 3.3 RP2350 + µOS++ IIIe SMP Port & Coherent Atomics

- **SIO spinlock assignment:** `0` = µOS++ kernel lock, `1` = UART0, `2` = user
  barriers, `31` = `tlb_smmu` lock (always taken last; safe even if a fault
  escalates to `HardFault` while `PRIMASK=1`).
- **Per-thread address space binding (`tlb_uos_bind_thread()`):** Inside the
  fault handler, `tlb_port_current_space()` reads
  `os::rtos::scheduler::current_thread_[cpu]` and maps it to the thread's
  `tlb_space_t*`, falling back to the global shared space. Threads can migrate
  freely between Core 0 and Core 1 while keeping their private address space.
- **Coherent cross-core & cross-ISA atomics:** Raw RP2350 SRAM has no
  cross-core global exclusive monitor (hardware `LDREX`/`STREX` on SRAM is
  local to each core). Inside `tlb_smmu`'s virtual window, `LDREX`/`STREX`
  reservations are tracked per core and invalidated on any store from either
  core under SIO spinlock `31` — giving RP2350 true coherent cross-core
  `LDREX`/`STREX` atomics (`2000/2000` verified in Stage 4). For heterogeneous
  mode (Section 8.6), `tlb_space_access()` and `tlb_space_amo()` expose the
  exact same spinlock-31 serialization + ARM exclusive invalidation to Hazard3
  RISC-V on Core 1, and `tlb_uos_smp_relaunch_core1_arm()` cleanly restores
  Core 1 to ARM SMP when RISC-V tasks finish.

# 4. Usage Example (Application Code Linking `libtlb_smmu.a`)

```cpp
#include <tlb_smmu/uos_smp.h>

/* Linker-placed VRAM arrays (0 bytes of SRAM consumed at boot!): */
TLB_VRAM_BSS  static double   g_matrix[1500][1500];  /* 18 MB demand-zero */
TLB_VRAM_DATA static uint32_t g_lut[2048] = { 1, 2, 3, 4 }; /* Flash CoW */

static uint8_t s_frames[128 << 10] __attribute__((aligned(4096)));

int os_main(int, char**) {
    tlb_uos_smp_launch_core1();          /* 1. Start Core 1 + idle1 + IPIs */

    tlb_uos_cfg_t cfg = {};
    cfg.frames                = s_frames;
    cfg.nframes               = 32;              /* 128 KB SRAM frame pool */
    cfg.swap_kind             = TLB_SWAP_SDCARD; /* 1 GB microSD swap */
    cfg.clean_sd_swap         = true;            /* clean SD swap on boot */
    cfg.malloc_vram_threshold = 8192;            /* malloc/new >= 8 KB -> VRAM */
    tlb_uos_smp_init(&cfg, nullptr);     /* 2. Init MMU, auto-map .vram_* */

    /* 3. Standard C++ new[]/delete[] & C malloc()/free() work up to 256 MB! */
    int   *small  = new int[32];                /* 128 B  -> fast SRAM */
    float *tensor = new float[4 * 1024 * 1024]; /* 16 MiB -> VRAM + SD swap! */
    tensor[4194303] = 777.5f;
    delete[] tensor;                            /* frees frames & L2 tables */
    delete[] small;

    /* 4. Direct access to linker-placed 18 MB static arrays: */
    g_matrix[1499][1499] = 3.1415926535;
}
```

## 4.1 Linker-Script `VRAM` Sections (`.vram_bss` & `.vram_data` CoW)

Declaring a `VRAM (rw) : ORIGIN = 0x60000000, LENGTH = 256M` memory region in
your linker script (`demo.ld`) lets ordinary static C/C++ arrays live in
virtual memory while `arm-none-eabi-size -A` reports their exact sizes without
overflowing the 520 KB SRAM region:

```ld
MEMORY {
    FLASH (rx)  : ORIGIN = 0x10000000, LENGTH = 16M
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 520K
    VRAM  (rw)  : ORIGIN = 0x60000000, LENGTH = 256M
}
SECTIONS {
    .vram_data : ALIGN(4096) {
        __vram_data_start__ = .;
        *(.vram_data .vram_data.*)
        . = ALIGN(4096);
        __vram_data_end__ = .;
    } > VRAM AT> FLASH
    __vram_data_load__ = LOADADDR(.vram_data);

    .vram_bss (NOLOAD) : ALIGN(4096) {
        __vram_bss_start__ = .;
        *(.vram_bss .vram_bss.*)
        . = ALIGN(4096);
        __vram_bss_end__ = .;
    } > VRAM
}
```

`tlb_uos_smp_init()` inspects the weak linker symbols automatically at boot:
- **`.vram_bss` (`TLB_VRAM_BSS`):** Mapped `TLB_MAP_ANON | TLB_MAP_FIXED`
  (demand-zero, 0 bytes in Flash, 0 bytes in SRAM until touched).
- **`.vram_data` (`TLB_VRAM_DATA`):** Mapped `TLB_MAP_DIRECT | TLB_MAP_PRIVATE`
  against `__vram_data_load__` in Flash (Copy-on-Write: reads come straight
  from Flash, only mutated pages allocate frames / spill to swap).

Measured `arm-none-eabi-size -A build-250000/tlb-smp-demo.elf` output:

```
.text                42468    0x10000000   (Flash: µOS++ IIIe SMP + demo)
.data                20104    0x20000000   (SRAM: libtlb_smmu.a hot engine)
.bss                269324    0x20005000   (SRAM: 128 KB frames + 32 KB swap bitmap)
.heap                16384    0x20046c00   (SRAM: small < 8 KB allocations & stacks)
.stack                8192    0x2004ac00   (SRAM: Core 0 MSP)
.vram_data            8192    0x60000000   (VRAM: 8 KB Flash-backed CoW LUT)
.vram_bss         18001920    0x60002000   (VRAM: 18 MB static double[1500][1500])
```

## 4.2 Hybrid `malloc`/`free` & C++ `new[]`/`delete[]` (`MMAP_THRESHOLD`)

Because µOS++ IIIe routes **both** C `malloc`/`calloc`/`realloc`/`free` and C++
`operator new`/`operator delete` through `os::estd::pmr::get_default_resource()`,
`tlb_uos_enable_vram_heap(threshold)` (or `cfg.malloc_vram_threshold = 8192`)
installs `tlb_hybrid_memory_resource` with zero changes to µOS++ or `newlib`:

- **Allocations `< threshold` (`< 8 KB`):** Served from the original fast SRAM
  `.heap` free store (safe for RTOS objects, thread stacks, and DMA).
- **Allocations `>= threshold` (`>= 8 KB`):** Served by `tlb_vmalloc_global()`
  inside the 256 MB VRAM window with an **automatic trailing 4 KB guard page**
  to catch heap buffer overflows.
- **`free(ptr)` / `delete[] ptr`:** Checks `tlb_in_window(ptr)` in O(1) — VRAM
  pointers call `tlb_vfree(ptr)` (reclaiming frames, swap slots, and L2 tables);
  SRAM pointers go back to the SRAM free store.
- **Lock-order safe:** µOS++ holds kernel spinlock `0` when calling
  `do_allocate`/`do_deallocate`, and `tlb_vmalloc_global()` acquires `tlb_smmu`
  spinlock `31` strictly underneath (`0 → 31`, never reversed).

**Important linker rule when linking `libtlb_smmu.a`:** Link the archive with
`-Wl,--whole-archive libtlb_smmu.a -Wl,--no-whole-archive` (plus
`-Wl,--gc-sections`) so `MemManage_Handler`, `HardFault_Handler`, and the early
constructor cleanly override the BSP's weak default symbols, and place
`*libtlb_smmu.a:(.after_vectors* .text*)` in SRAM inside your linker script for
zero-wait-state Software TLB latency.

# 5. Measured Hardware Results on Waveshare RP2350-PiZero

Measured on real **Waveshare RP2350-PiZero (RP2350B rev 3, 16 MB Flash, 520 KB
SRAM, 8 MB PSRAM on GPIO47, 32 GB microSD on SPI1 25.0 MHz, 1 GB MBR `0x82`
swap)** linking `libtlb_smmu.a` (`128 KB` / 32 SRAM frames, `256` L2 tables in
PSRAM, total SRAM footprint **`306.6 KB / 520 KB`** including `.heap` + `.stack`):

| Stage & Metric | 150 MHz (1.10 V Official) | **250 MHz (1.25 V Overclock)** |
| --- | ---: | ---: |
| **Stage 1**: `tlb_mmap` 64 MB + 128 MB = **192 MB sparse** | 4,296 cyc (`28.6 µs`), 3 L2 (6 KB), 4 frames | **4,879 cyc (`19.5 µs`)**, 3 L2 (6 KB), 4 frames |
| **Stage 1**: `tlb_vmalloc(8 KB)` trailing guard overflow trap | **PASS** (`reason=1`) | **PASS** (`reason=1`) |
| **Stage 2** (16 pages, 16,000 reads): TLB Bypass (PSRAM L2 walk) | 993 cyc/op (`6.62 µs`) | **988 cyc/op (`3.95 µs`)** |
| **Stage 2**: 1-Entry Cache (old `smmu` mode) | 1,138 cyc/op (`7.58 µs`), 0/16,000 hits (0.0%) | **1,132 cyc/op (`4.53 µs`)**, 0/16,000 hits (0.0%) |
| **Stage 2**: **32-Entry 2-Way ASID Soft-TLB** | **532 cyc/op (`3.54 µs`)**, 15,984/16,000 hits (**99.9%**, **`2.13×`**) | **531 cyc/op (`2.12 µs`)**, 15,984/16,000 hits (**99.9%**, **`2.13×`**) |
| **Stage 3**: Dual-core µOS++ per-thread private 2 × 16 MB @ `0x60000000` (ASID 1 & 2, 49 SD swap-out/in) | **PASS** (`err=(0,0)`) | **PASS** (`err=(0,0)`) |
| **Stage 4A**: Dual-core virtual `LDREX`/`STREX` atomics | **2,000 / 2,000 PASS** | **2,000 / 2,000 PASS** |
| **Stage 4B**: Core 0 `tlb_mprotect(READ)` → Core 1 hot TLB shootdown | **PASS** (`10` shootdowns) | **PASS** (`10` shootdowns) |
| **Stage 5**: 256 KB persistent `tlb_mmap(SHARED)` + `msync` + `madvise(DONTNEED)` | **PASS** (0 bad, 32/32 free) | **PASS** (0 bad, 32/32 free) |
| **Stage 6**: Dual-core hw-FPU `float` `300 × 300` solver via `libtlb_smmu.a` | 1,677 ms (`c0=32/c1=23`, `max_err=2.265e-6`) | **1,367 ms** (`c0=32/c1=23`, `max_err=2.265e-6`) |
| **Stage 7A / 7B**: Linker `.vram_bss` (`18 MB`) + `.vram_data` (Flash CoW) | **PASS** (18 MB static + 2 CoW breaks) | **PASS** (18 MB static + 2 CoW breaks) |
| **Stage 7C / 7D / 7E**: `new int[32]` (SRAM), **`new float[4M]` (`16 MiB` in `6 µs`, SD swap + guard)**, **`malloc(32 MiB)` / `free`** | **PASS** | **PASS** (`swap out=46 in=40`, guard=ok) |
| **Totals** (checks / SD I/O / errors / leaked frames) | **56/56 PASS**, 505 rd / 399 wr, **0 err**, 32/32 free | **56/56 PASS**, 505 rd / 399 wr, **0 err**, 32/32 free |

# 6. Building & Running (`150 MHz` / `250 MHz` & Configuration)

| Variable | Default | Options & Effect |
| --- | :---: | --- |
| `SYS_KHZ` | `250000` | `150000` (150 MHz @ 1.10 V official), `250000` (250 MHz @ 1.25 V overclock), `200000`, `120000`, `100000`, `48000`. |
| `SD_SPI_MHZ` | `25` | SPI1 microSD clock in MHz (`25`, `15`, `12`). |
| `FRAMES_KB` | `128` | Physical SRAM frame pool in KB (`128` = 32 × 4 KB frames). |
| `INTERACTIVE` | `0` | `rp2350-unix-lite`: `0` = automated OpenOCD semihosting suite (`71/71 PASS`); `1` = live UART0 interactive shell. |
| `RV_TOOLCHAIN` | xPack RV32 GCC | `rp2350-unix-lite`: path to `riscv-none-elf-gcc` / `objcopy` (`15.2.0`+) for building `rv_sup` and `apps_rv/*`. |
| `DEV` | `/dev/ttyACM0` | Serial device override for `./shell.sh`, `./mux.py`, and `./xfer.py`. |
| `EXTRA_DEFS` | *(empty)* | Extra compiler `-D` flags (e.g., `-DTLB_SETS=32`, `-DPICO2_LED_PIN=5`). |

```sh
# Build standalone archive libtlb_smmu.a (250 MHz and 150 MHz):
cd tlb_smmu
make SYS_KHZ=250000                          # -> build-250000/libtlb_smmu.a
make SYS_KHZ=150000                          # -> build-150000/libtlb_smmu.a

# Build & run the 7-stage dual-core µOS++ IIIe SMP hardware demo:
cd tests/rp2350-smp-demo
make SYS_KHZ=250000 && ./run.sh build-250000/tlb-smp-demo.elf
make SYS_KHZ=150000 && ./run.sh build-150000/tlb-smp-demo.elf
```

# 7. Hard RP2350 Silicon Limits

Even with a Linux-identical API and 32-entry Software TLB, five physical
RP2350 constraints remain:

1. **No hardware TLB:** Every direct pointer access (`Tier C`) still enters
   `MemManage` (~2.12 µs @ 250 MHz on a Soft-TLB hit; ~4–8 µs over Core 1 → Core 0
   RPC from Hazard3 RISC-V). Use `tlb_pin()` or `tlb_read()`/`tlb_write()`
   (`Tier B`) for tight numerical/audio/video inner loops.
2. **No code execution (`PROT_EXEC`) and no CPU stacks** inside the virtual
   window (instruction fetch and exception stacking cannot be emulated).
3. **No direct DMA to virtual addresses:** DMA bypasses the MPU and must use
   the physical SRAM pointer returned by `tlb_pin()`.
4. **Blocking SD swap in bare/spinlock mode:** SD transfers hold SIO spinlock
   `31` for ~2.1–2.3 ms; workloads needing microsecond ISR latency should use
   PSRAM swap (`TLB_SWAP_PSRAM`) or an async RTOS pager thread.
5. **Hazard3 rev 3 PMP + raw `AMO` stall:** On RP2350 rev 3 silicon, executing
   a raw RISC-V `amoadd.w` directly against a locked-denied PMP address in
   `0x60000000`–`0x6FFFFFFF` stalls the Hazard3 pipeline rather than trapping
   (`mcause = 7`). RISC-V apps therefore use `sys->atomic_add()` (which routes
   through `tlb_space_amo()` under SIO spinlock `31` and invalidates ARM
   exclusive monitors) for cross-ISA atomic RMW inside POSIX SHM.

# 8. `RP2350-UnixLite`: Native 250 MHz Heterogeneous Unix-Lite OS (`tlb_smmu/tests/rp2350-unix-lite/`)

To demonstrate the most practical Unix-like architecture on RP2350 (native
250 MHz code & stacks + `libtlb_smmu.a` virtual memory + real microSD storage +
auto-switching ARM Cortex-M33 / Hazard3 RISC-V), `tlb_smmu/tests/rp2350-unix-lite/`
puts every piece together into a tiny multitasking OS (**`367.2 KB / 504 KB`**
SRAM automated / **`369.1 KB / 504 KB`** interactive, plus `8 KB` reserved at
`0x2007E000`–`0x2007FFFF` for the Hazard3 supervisor & RPC mailbox, `8 KB`
RP2350 Scratch X/Y, and `16 MB` linker `.vram_bss`):

- **Coexisting Dual-Partition microSD Storage:**
  - **MBR Partition 1 (`29,408 MiB` FAT32):** Bare-metal `fat32.cpp` driver
    providing `ls`, `cat`, `write`, and `rm`, serializing every SPI1 sector
    transfer under `tlb_port_lock()` (SIO spinlock `31`) so filesystem I/O
    never collides with `libtlb_smmu.a` swap I/O. GP5 LED flashes strictly
    during active microSD reads/writes.
  - **MBR Partition 2 (`1,024 MiB` raw swap):** Automatically cleaned on boot
    via `tlb_sd_clean_swap()` and managed transparently by `libtlb_smmu.a`.
- **Dynamic Multi-ISA PIC Userland Loader (`unix_abi.h`, `apps/`, `apps_rv/`):**
  - Up to **`kMaxProcs = 4`** simultaneous processes run in zero-wait-state
    `8 KB` SRAM execution slots (`s_procs[0..3].code[8192]`, with a `16 KB`
    main/guest stack and `4 KB` worker stack per slot).
  - **8 pre-installed ARM Thumb-2 (`UPIC`) binaries** (`HELLO.BIN` = 360 B,
    `VMEM.BIN` = 636 B, `SMPAPP.BIN` = 1,280 B, `PROD.BIN` = 488 B, `CONS.BIN`
    = 496 B, `QUIET.BIN` = 200 B, `CASE.BIN` = 220 B, `MAT-ARM.BIN` = 3,264 B;
    plus build-on-demand `CALC.BIN` = 408 B) and **8 pre-installed Hazard3
    RISC-V (`URV3`) binaries** (`H-RV.BIN` = 556 B, `PROD-RV.BIN` = 596 B,
    `CONS-RV.BIN` = 584 B, `CASE-RV.BIN` = 280 B, `VMEM-RV.BIN` = 584 B,
    `SMP-RV.BIN` = 832 B, `QUIET-RV.BIN` = 244 B, `MAT-RV.BIN` = 7,508 B).
    Both roots (§8.7) install the same 16 apps.
  - Every app receives the full **27-syscall** `unix_api_t` table (VRAM,
    bulk `vread`/`vwrite`, POSIX SHM, FAT32 I/O, SMP threads, dynamic PTY I/O,
    and cross-ISA `atomic_add`).
  - Each process gets its own private `tlb_space_t` (unique **ASID**). When an
    app exits or is `kill`ed, `proc_reap_slot()` closes its dynamic PTY,
    destroys its address space (reclaiming all frames, swap slots, and L2
    tables), and automatically restores Core 1 to native µOS++ SMP once no
    guest-ISA tasks remain.
- **Interactive VT100 UART0 Shell (`shell.sh` + `test-shell.py`, `26/26` checks):**
  - Full VT100/ANSI line editor over UART0 (`115200 8N1`): **Left/Right arrows**
    for mid-line cursor movement & insertion, **Up/Down arrows** for a
    **16-entry command history** ring buffer, **Home/End** (`Ctrl-A`/`Ctrl-E`),
    **Backspace** & **Delete** (`ESC [ 3 ~`), **`Ctrl-C`** (cancel current
    input line, or abort apps during `wait`), **`Ctrl-L`** (clear screen), and
    **`exit`** / **`quit`** (cleanly closes `shell.sh` and restores your host
    terminal while leaving the board ready for `./shell.sh --attach`).
  - Complete command set: `help`, `uname`, `arch`, `echo <txt>`, `ls`,
    `cat <f>`, `write <f> <txt>`, `rm <f>`, `rx <f> <sz>`, `tx <f>`, `free`,
    `ps`, `shm [rm <n>|clear]`, `exec <bin>`, `spawn <b1> [b2..b4]`,
    `kill <pid|name|all> [...]`, `wait`, `mux [on|off]`, `vtest`, `exit`.
- **Current Hardware Verification Summary (Waveshare RP2350-PiZero @ 250 MHz):**
  - **Automated boot suite (`INTERACTIVE=0` / boot self-test): `71/71 PASS` on
    the ARM root and `71/71 PASS` on the RISC-V root (§8.7)** — covers
    FAT32 (`ls`/`cat`/`write`/`rm`), `HELLO.BIN`, headless `QUIET.BIN`
    (`/XXX.TXT`), interactive keyboard `CASE.BIN`, dual-core `SMPAPP.BIN`,
    ARM↔ARM POSIX SHM (`PROD.BIN` + `CONS.BIN`), 3-app SMP `spawn`,
    `H-RV.BIN` (`/HELLORV.LOG`), bidirectional ARM↔RISC-V POSIX SHM
    (`PROD.BIN` + `CONS-RV.BIN` and `PROD-RV.BIN` + `CONS.BIN` + `CASE-RV.BIN`),
    4-app mixed `2×ARM + 2×RV32` (`PROD.BIN` + `CONS-RV.BIN` + `CASE.BIN` +
    `VMEM-RV.BIN`), post-switchback `SMPAPP.BIN` (`cpus=0+1`), `vtest` (16 MiB
    `new[]` + 16 MiB `.vram_bss`), `0` SD errors, `32/32` SRAM frames free,
    plus two scheduler checks (§8.3): two busy unpinned threads run one per
    core, and `SMPAPP.BIN`'s sleeping threads report `getcpu()` on both cores.
  - **Live UART0 suites:** `./shell.sh --test` (26 checks) and
    `./shell.sh --mux-test` (19 checks over framed dynamic PTYs).

*Build & run commands (automated test vs interactive UART0 / dynamic PTY mux):*

```sh
cd tlb_smmu/tests/rp2350-unix-lite
# Automated 69-check heterogeneous boot verification via OpenOCD:
make SYS_KHZ=250000 && ./run.sh build-250000/rp2350-unix-lite.elf

# Build, flash, and open plain interactive `rp2350-arm:/# ` shell ('exit' or Ctrl-] quits):
./shell.sh

# Attach without re-flashing, open split-screen TUI or Linux PTYs, or run live UART0 tests:
./shell.sh --attach
./shell.sh --mux                     # dynamic split-screen TUI (Ctrl-W/F2/click to focus!)
./shell.sh --pty                     # /tmp/rp2350-root + on-demand /tmp/rp2350-tty1..N
./shell.sh --test                    # 26-check live UART0 shell + line-editor test
./shell.sh --mux-test                # 19-check live dynamic PTY + SHM + keyboard test
```

> **Reading `run.sh` results.** `/dev/ttyACM0` on the Pi-Zero setup is the
> XV-Link CMSIS-DAP probe's own USB serial bridge: while `run.sh` keeps
> OpenOCD on the probe for semihosting, a terminal on that port shows
> nothing. `shell.sh` releases the probe after flashing, so its UART works.
> Semihosting is written from Core 0 only (Core 1 has no debug enable,
> and is reset at every guest switch). Threads are unpinned, so the shell may
> finish the self-test on Core 1: then `run.sh` shows no `RESULT` line although
> the test passed. The authoritative verdict is `s_fail`/`s_pass` in SRAM
> (`nm` the ELF for `_ZL6s_fail`, `_ZL6s_pass`; `mdw` them on `rp2350.cm0`).

## 8.1 Creating, Linking & Installing Your Own Userland PIC Apps on FAT32

Userland applications on `RP2350-UnixLite` are standalone **flat
position-independent (PIC) binaries** — either **Arm Cortex-M33 Thumb-2**
(`UPIC` magic, `apps/`) or **Hazard3 RV32IMAC** (`URV3` magic, `apps_rv/`) —
stored as ordinary files on **MBR Partition 1 (FAT32, 29 GB)**. Because the
kernel loads each app into any free `8 KB` SRAM execution slot
(`s_procs[0..3].code`, `kMaxProcs = 4`), the app must run identically at **any**
SRAM address with zero relocations.

### Step 1 — Understand the PIC Linker Script (`apps/app.ld`)

Every userland app is linked with `tlb_smmu/tests/rp2350-unix-lite/apps/app.ld`:

```ld
SECTIONS {
    . = 0x00000000;
    .header : {
        KEEP(*(.upic_header))     /* 16-byte UPIC header at exact byte offset 0 */
    }
    .text : ALIGN(4) {
        *(.text.app_entry)        /* Entry function pinned at exact byte offset 16 */
        *(.text .text.*)          /* Remaining PIC Thumb-2 helper functions */
        *(.rodata .rodata.*)      /* PC-relative read-only constants */
        . = ALIGN(4);
    }
    /DISCARD/ : {
        *(.comment) *(.ARM.*) *(.note*) *(.eh_frame*) *(.bss*) *(.data*)
    }
}
```

Why each piece of `app.ld` is written this way:

- **`. = 0x00000000;`:** Links the image relative to offset `0` so `objcopy -O binary` emits a compact flat binary with no leading padding.
- **`.header` (`KEEP(*(.upic_header))`):** Places the 16-byte `upic_header_t` (`magic = "UPIC"`, `entry_offset = 16`) at offset `0`. The kernel checks `hdr->magic == UPIC_MAGIC` before jumping in.
- **`*(.text.app_entry)` first in `.text`:** Guarantees `app_entry()` begins at byte offset `16`, so the kernel jumps cleanly to `(slot_base + hdr->entry_offset) | 1` (Thumb bit set).
- **Discarding `.data*` and `.bss*`:** Prevents accidental absolute-address global variables (which would point to `0x000000xx` instead of the loaded SRAM slot!). Apps keep state on their **16 KB main stack** (`4 KB` worker stack), inside their **private 255 MB virtual address space** (`sys->mmap()` / `sys->vmalloc()`), or in **1 MB global POSIX SHM** (`sys->shm_open()`).

### Step 2 — Write Your App Against `unix_abi.h` (`apps/myapp.c`)

All OS services come through the `const unix_api_t *sys` pointer passed in `r0`
(ARM) or `a0` (RISC-V) — **27 syscalls**, zero `libc` needed:

| Syscall (`sys->...`) | Purpose |
| --- | --- |
| `puts(s)`, `put_hex(p, v)`, `put_dec(p, v)` | Terminal output (plain UART0, or auto-routed to this app's dynamic PTY `tty1..tty8` in `mux on` mode) |
| `getc()`, `getc_nonblock()` | Interactive keyboard input routed to this app's dynamic PTY (`-1` on `kill` or empty) |
| `mmap(addr, len, prot, flags)`, `munmap(addr, len)` | Map/unmap private virtual memory (up to **255 MB** in this process's ASID: `0x60000000`–`0x6FEFFFFF`) |
| `mprotect(addr, len, prot)` | Change page permissions (`U_PROT_READ`, `U_PROT_RW`, `U_PROT_NONE`) |
| `vmalloc(bytes)`, `vfree(ptr)` | Allocate/free demand-zero private virtual buffers with trailing 4 KB guard page |
| `shm_open(name, bytes, flags)`, `shm_close(name)`, `shm_unlink(name)` | POSIX named shared memory IPC in global **`0x6FF00000`–`0x6FFFFFFF` (`1 MB`)** shared across ARM & RISC-V |
| `atomic_add(addr, delta)` | Cross-ISA hardware-coherent atomic fetch-add (SIO spinlock `31` + ARM exclusive invalidation) |
| `vread(va, dst, len)`, `vwrite(va, src, len)` | Bulk block copy between VRAM (`0x60000000`) and a local SRAM/stack buffer (1 page lookup per page instead of 1 trap per element; rejects VRAM `dst`/`src`) |
| `getpid()`, `getcpu()`, `getasid()`, `cycles()` | Query PID, CPU core (`0`/`1`), private ASID, and DWT (`CYCCNT`) / RV32 (`mcycle`) counter |
| `read_file(name, dst, max, &got)`, `write_file(name, src, len)` | Read/write files directly on FAT32 Partition 1 (`29 GB`) |
| `yield()`, `sleep_ms(ms)`, `should_stop()` | Yield/sleep cooperatively; `should_stop()` becomes non-zero on `kill` (or `Ctrl-C` during `wait`) |
| `thread_create(fn, arg)`, `thread_join(tid)` | Spawn/join an unpinned SMP worker thread sharing this ASID (ARM; returns `-1` on RV32) |

Minimal complete template (`apps/myapp.c`):

```c
#include "../unix_abi.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = { UPIC_MAGIC, 16u, 0u, 0u };

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  /* Allocate a private 8 MB virtual array in this process's ASID: */
  float* buf = (float*)sys->mmap ((void*)0x60000000u, 8u << 20, U_PROT_RW,
                                  U_MAP_ANON | U_MAP_FIXED);
  if (buf == U_MAP_FAILED)
    return -1;

  /* Hardware FPU (FPv5-SP-D16) works natively at 250 MHz! */
  buf[0]       = 1.5f * (float)(arg + 1u);
  buf[2097151] = buf[0] + 42.0f;
  int ok       = (buf[2097151] == buf[0] + 42.0f);

  sys->munmap (buf, 8u << 20);
  return ok ? (int)sys->getasid () : -2;
}
```

### Step 3 — Compile & Strip to a Flat `.BIN` File

```sh
cd tlb_smmu/tests/rp2350-unix-lite
CROSS=arm-none-eabi-   # or full path to your xPack arm-none-eabi- prefix

${CROSS}gcc -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
  -fPIC -Os -ffreestanding -nostdlib -Wall -Wextra -std=gnu11 \
  apps/myapp.c -Tapps/app.ld -nostdlib -Wl,--build-id=none -o myapp.elf

${CROSS}objcopy -O binary myapp.elf MYAPP.BIN
ls -l MYAPP.BIN   # must be <= 8192 bytes (fits in 8 KB SRAM proc slot)
```

### Step 4 — Install `MYAPP.BIN` onto FAT32 Partition 1 & Run It!

There are **three ways** to install your new app onto the microSD card:

- **Option A — Direct UART0 upload from Linux (recommended — never remove the microSD card or re-flash!):**
  ```sh
  cd tlb_smmu/tests/rp2350-unix-lite
  make app-calc                      # compiles apps/calc.c -> CALC.BIN (408 B)
  ./shell.sh --push CALC.BIN         # uploads over /dev/ttyACM0 (0.19 s, CRC32) & stays in shell!
  # Right inside the rp2350-arm:/# prompt:
  #   exec CALC.BIN                  # runs uploaded CALC.BIN in background (auto-reaps on exit)
  #   wait                           # wait for finite CALC.BIN to finish
  #   cat CALC.LOG                   # -> CALC PID=.. CPU=.. ASID=.. SUM=340 OK
  ./shell.sh --pull CALC.LOG         # downloads /CALC.LOG back to Linux w/ CRC32!
  ```
- **Option B — Direct copy on your Linux PC (zero kernel re-flash!):**
  1. Insert the 32 GB microSD card into your PC and mount Partition 1 (29 GB
     FAT32 — Partition 2 swap is untouched).
  2. Copy the binary using an **8.3 uppercase filename**:
     ```sh
     cp MYAPP.BIN /media/$USER/RP2350_DATA/MYAPP.BIN
     sync
     ```
  3. Re-insert the microSD card into the Pi-Zero, attach (`./shell.sh --attach`),
     and run it immediately:
     ```text
     rp2350-arm:/# ls
     rp2350-arm:/# exec MYAPP.BIN
     rp2350-arm:/# spawn MYAPP.BIN VMEM.BIN
     ```
- **Option C — Auto-seed on boot via `Makefile`:**
  1. Add `$(BUILD)/apps/myapp.bin` to the `$(BUILD)/seed_apps.h` target in
     `tlb_smmu/tests/rp2350-unix-lite/Makefile`.
  2. In `main.cpp`, add:
     ```cpp
     fat32_write_file (&g_fs, "MYAPP.BIN", g_seed_myapp_bin, sizeof (g_seed_myapp_bin));
     ```
  3. Rebuild & flash with `./shell.sh`.

## 8.2 Host ↔ RP2350 UART0 File Transfer Protocol (`rx` / `tx` & `xfer.py`)

`xfer.py` (invoked directly or via `./shell.sh --push` / `--pull` / `--cmd`)
exchanges arbitrary binary or text files (up to `16 KB` per transfer) between
your Linux host and **FAT32 Partition 1** over `/dev/ttyACM0` (`115200 8N1`):

- **Upload (`rx <FILENAME> <SIZE>` / `./shell.sh --push local [REMOTE]`):**
  1. Board replies `RX_READY <SIZE>`.
  2. Host streams 64-byte raw chunks encoded as ASCII hex with an IEEE 802.3
     CRC32 per chunk (`D <hex128> <crc32>\n`); the board verifies each chunk
     and replies `OK` (or `NAK` for automatic retry).
  3. Host finishes with `E <full_crc32>\n`; the board verifies the full-file
     CRC32, commits the file to FAT32 Partition 1 via `fat32_write_file()`,
     and replies `RX_OK <FILENAME> <SIZE> 0x<CRC>`.
- **Download (`tx <FILENAME>` / `./shell.sh --pull REMOTE [local]`):**
  1. Board reads the file from FAT32 Partition 1 and emits
     `TX_BEGIN <SIZE> <FULL_CRC32>`, followed by `D <hex128> <chunk_crc32>`
     lines and `TX_END`.
  2. Host checks every chunk CRC32 and the full-file CRC32 before writing the
     local file.
- **Note:** Close any open interactive `./shell.sh` session (`exit` or
  `Ctrl-]`) before running `--push` / `--pull` so `/dev/ttyACM0` is free
  (`TIOCEXCL` prevents two terminals from colliding on the same UART).

### Rules & Limits for PIC Userland Apps

1. **Binary size limit:** Default SRAM code slot is **`8,192 B`** (`proc_slot_t::code[8192]` in `main.cpp`; enlarge or place slots in cached PSRAM `0x11xxxxxx` if you need larger apps).
2. **No mutable global/static variables:** Keep small locals/tile buffers on the **16 KB main stack** (`4 KB` worker stack), large private buffers in **`sys->mmap()` / `sys->vmalloc()`** (up to 255 MB per process, automatically freed on exit!), and cross-process state in **`sys->shm_open()`** (`0x6FF00000`, 1 MB).
3. **Avoid absolute `.rodata` string pointers:** Either build short strings on the stack (as in `apps/hello.c`) or verify with `arm-none-eabi-objdump -d myapp.elf` that all loads are PC-relative (`ldr rX, [pc, #imm]`, no `.got` relocations).
4. **8.3 filenames on FAT32:** Name binaries `<= 8` chars + `.BIN` (e.g., `MYAPP.BIN`, `SOLVER.BIN`).

## 8.3 Unpinned SMP Scheduling & Multi-Threaded PIC Apps (`SMPAPP.BIN`)

Every PIC process in `RP2350-UnixLite` now runs **unpinned** across **both** Cortex-M33 cores (`cpu_affinity = Core 0 | Core 1`), just like Linux:

- **Automatic Boot-Time Core 1 MPU Setup (`libtlb_smmu.a`):** `tlb_uos_smp_init()` automatically signals Core 1's idle thread to install its Cortex-M33 MPU trap window (`0x60000000`–`0x6FFFFFFF`) and DWT cycle counter before any user thread spawns. Any process thread can start on Core 0 or Core 1 and migrate transparently between cores while carrying its private 256 MB ASID space (`tlb_port_current_space()` looks up `os::rtos::scheduler::current_thread_[cpu]`).
- **One App Using BOTH Cores Simultaneously (`thread_create` / `thread_join` / `sleep_ms` / `should_stop`):** `unix_abi.h` exposes four multi-threading & lifecycle syscalls so a single ARM PIC binary can spawn a worker thread inside its **own private ASID virtual address space**:
  - `int tid = sys->thread_create (worker_fn, arg);` — creates a second unpinned µOS++ SMP thread (`upic-w`, 4 KB stack) bound to the exact same `tlb_space_t` (same ASID) and nudges the peer core via `port_smp_ipi()`.
  - `int rc = sys->thread_join (tid);` — waits cleanly for the worker thread to finish and reaps its stack/binding (any unjoined worker is also automatically reaped by `proc_reap_slot()` before ASID teardown).
  - `sys->sleep_ms (ms);` — sleeps via µOS++ `sysclock.sleep_for(ms)`, yielding the core to other threads/apps.
  - `sys->should_stop ();` — returns non-zero when the user runs **`kill <pid|name|all>`** in the Root Shell (or presses `Ctrl-C` while blocked in `wait`), giving infinite-loop apps like `SMPAPP.BIN` (`1,280 B`) and `VMEM.BIN` (`636 B`) clean `SIGINT`-style graceful shutdown.
- **Multiple Simultaneous Apps Share All Cores:** Up to **4 concurrent processes** (`kMaxProcs = 4`, up to 8 unpinned ARM threads total) can run simultaneously via `spawn <b1> <b2> [b3] [b4]`, dynamically sharing Core 0 and Core 1 under µOS++ IIIe SMP while keeping their private 255 MB virtual address spaces isolated by distinct ASIDs.
- **Zero-Relocation PIC Worker Functions:** Declaring `static __attribute__((noinline)) int worker_fn(...)` lets ARM GCC (`-fPIC`) compute the function address with pure PC-relative `ldr r0, [pc, #off]; add r0, pc` (zero GOT, zero relocations).
- **Hardware-Verified SMP Behavior (`SMPAPP.BIN`, 1,280 B, 250 MHz):**
  - `exec HELLO.BIN` -> `cpus=0+1`, `asid=1`, `exit 0x101` (migrated across both cores mid-run).
  - `exec SMPAPP.BIN` -> **`cpus=0+1`**, `t0` (lower 4 MB) + `t1` (upper 4 MB) continuously verify 8 MB coherently (`[SMPAPP t0/t1] iter=0, 1, 2, ...`) until `kill SMPAPP.BIN` (`[SMPAPP] t0+t1 8MB OK`, `exit 0x40x`).
  - `spawn HELLO.BIN VMEM.BIN SMPAPP.BIN` -> **3 simultaneous apps (4 userland threads + shell)** sharing 2 Cortex-M33 cores (`AFF=0+1`) with live microSD swap-outs/swap-ins, `0` SD errors, and `32/32` SRAM frames free after `kill all`.

- **Wake Placement (µOS++ kernel, `thread::resume()`):** timeouts all expire on Core 0, the CPU that runs the RTOS clock. The kernel used to reschedule only the waking CPU, so a thread woken from `sleep_ms()` always landed on Core 0: Core 0, usually idle, took it at once, and Core 1, polling the shared ready list only on its own 1 ms SysTick, never found work. Light periodic apps such as `SMPAPP.BIN` therefore printed only `cpu=0` (measured: Core 1's SysTick was running, `SYST_CSR = 0x10007`). Now, when another online CPU in the thread's affinity is idle (`current_thread_[c] == os_idle_thread_core[c]`), that CPU gets the IPI and takes the thread; otherwise the waking CPU reschedules as before.
- **Self-Test Proof (both roots):**
  - `sched: 2 busy unpinned threads spread over CPU 0 and CPU 1` — two threads spin for 40 ticks without sleeping (measured: `spin0` on CPU 1, `spin1` on CPU 0).
  - `sched: SMPAPP.BIN threads ran on CPU 0 and CPU 1 (wake placement)` — per-process `getcpu_n[]` counters; measured `cpu=1` in 23 of 25 steps (5 of 25 before the kernel change).

## 8.4 Dynamic On-Demand Per-App PTY Multiplexer (`mux.py` — Dynamic TUI & Linux PTYs)

Virtual terminals are **completely decoupled from CPU count** and allocated **on demand only to apps that actually need a terminal**:

| Channel | Owner | Allocation |
|---|---|---|
| **`ch 0` (`root`)** | Root Kernel / Shell | Always open (`rp2350-arm:/# ` prompt, `ls`, `ps`, `free`, `cat`, `exec`/`spawn`) |
| **`ch 1..8` (`tty1..tty8`)** | Apps that call `puts`/`put_*`/`getc` | Allocated lazily on the **first** terminal write or read from any thread of that app (ARM or RISC-V), and closed automatically on process exit |
| **`none`** | Headless apps | Apps that never write to or read from a terminal open **zero** PTY channels and **zero** UI panes! |

- **Wire Protocol (ASCII-Safe, Atomic Dual-Core, Bidirectional):**
  - Plain UART0 mode is the **default** (`mux off`), keeping `./shell.sh`, `./test-shell.py`, and `./xfer.py` 100% compatible.
  - Sending `mux on` enables full-duplex framing (every TX frame is emitted atomically in one `uart::write()` under RP2350 SIO spinlock 1):
    - TX `\x1eO<ch><pid>:<name>\x1f` — dynamically opens app PTY `<ch>` when the app first prints or calls `getc()`.
    - TX `\x1e<ch><payload>\x1f` — output bytes for Root (`ch 0`) or dynamic app PTY (`ch 1..8`).
    - TX `\x1eC<ch>[K:]<exit_hex>\x1f` — closes app PTY `<ch>` on exit (`K:` on `kill` immediately closes its window / unlinks its dynamic PTY).
    - RX plain bytes -> Root Shell (`ch 0`); RX **`\x1eI<ch><bytes>\x1f`** -> routed into app `<ch>`'s 64-byte stdin ring buffer (`sys->getc()` / `sys->getc_nonblock()`).
  - On exit, `mux.py` automatically sends `mux off` to restore plain UART0 mode.
- **Three Host Views (`tlb_smmu/tests/rp2350-unix-lite/mux.py`, pure Python stdlib):**
  ```sh
  cd tlb_smmu/tests/rp2350-unix-lite

  # 1) Dynamic split-screen TUI (Ctrl-W, F2, or mouse click switches keyboard focus to ANY window!)
  ./shell.sh --mux          # Ctrl-] quits cleanly, Ctrl-K closes exited panes

  # 2) Bidirectional Dynamic Linux Pseudo-Terminals (type in ANY window via screen/picocom!)
  ./shell.sh --pty                  # /tmp/rp2350-root + on-demand /tmp/rp2350-tty1..N
  ./shell.sh --pty --slots 4        # pre-create tty1..tty4 if attaching before spawn
  #   Window 1: screen /tmp/rp2350-root
  #   Window 2: screen /tmp/rp2350-tty1   # bidirectional keyboard + display!

  # 3) Automated live hardware verification (dynamic PTYs + POSIX SHM + keyboard + kill)
  ./shell.sh --mux-test
  ```

## 8.5 POSIX-Style Named Shared Memory IPC (`0x6FF00000` – `0x6FFFFFFF`, 1 MB)

`libtlb_smmu.a` reserves the top **1 MB** of the 256 MB virtual window (**`0x6FF00000` – `0x6FFFFFFF`**, `TLB_SHM_REGION_SIZE = 1 << 20`) for POSIX-style named inter-process shared memory (`tlb_smmu/src/tlb_shm.c`):

- **Zero Collision & Zero SRAM L2 Overhead:**
  - `find_free_va_l()` keeps regular `tlb_mmap(NULL, ...)` and `tlb_vmalloc()` allocations below `0x6FF00000`.
  - The entire 1 MB IPC region fits inside **one single L2 page table (`2 KB` in PSRAM = `0 B` SRAM)**, and demand-zero allocates SRAM frames only for pages actually touched (swapping transparently to microSD if needed).
  - Every named segment automatically gets a trailing **4 KB guard page** to catch buffer overflows between segments.
- **Cross-ASID Visibility & Cross-Core Hardware-Coherent Atomics:**
  - Segments live in **`G.global` (`ASID = 0`)**. Because `tlb_touch_l()` automatically falls back from any private process ASID (`1..N`) to `G.global`, every spawned app (and kernel thread) sees the **exact same virtual address and physical frames** on Core 0 and Core 1.
  - ARMv8-M **`LDREX`/`STREX`/`LDAEX`/`STLEX`** (standard C11 `__atomic_*`) inside `0x6FF00000` are emulated atomically under SIO spinlock 31 — providing true cross-core lock-free ring buffers, counters, and queues despite RP2350 raw SRAM lacking a hardware global exclusive monitor.
- **Library & Userland API (`tlb_smmu/posix.h` & `unix_abi.h`):**
  - `void* tlb_shm_open (const char* name, size_t bytes, uint32_t flags);` (`TLB_SHM_CREAT` / `EXCL` / `TRUNC`; in PIC apps: `sys->shm_open(...)`)
  - `int tlb_shm_close (const char* name);` — decrements ref-count; segment data persists until unlinked (true POSIX semantics).
  - `int tlb_shm_unlink (const char* name);` — unmaps all pages, frees SRAM frames + microSD swap slots, and shoots down ASID-0 TLB entries on both cores.
  - `tlb_shm_stat()`, `tlb_shm_list()`, `tlb_shm_region_info()` — exposed via the shell command **`shm`**, **`shm rm <name>`**, and **`shm clear`**.
- **Non-Blocking Multitasking Shell & `kill` Command:**
  - `exec <bin>` and `spawn <b1> [b2..b4]` launch apps into free process slots (`kMaxProcs = 4`) and **return the `rp2350-arm:/# ` prompt immediately** so you can inspect `ps`, `free`, `shm`, launch additional apps, or manage files while background apps stream live into their dynamic PTY panes.
  - Finite apps (like `HELLO.BIN`) are **auto-reaped** within 2 ms of exit (freeing their ASID, SRAM frames, and closing their dynamic PTY).
  - **`kill <pid|name|all> [pid2|name2 ...]`** stops and reaps one or more running apps simultaneously — by PID (`kill 3 4`), by case-insensitive app name (`kill PROD.BIN CONS.BIN` or `kill prod cons`), or all at once (`kill all`) — and **immediately closes their terminal window(s) / dynamic PTY(s)** in `mux.py` (sending `\x1eC<ch>K:0x...\x1f`; when the last window closes, Root Shell expands back to full screen!). **`wait`** blocks until finite background apps finish.
- **Headless (No-Window) App (`QUIET.BIN`, 200 B):**
  - `apps/quiet.c` never calls `puts`/`put_*`/`getc`, so it runs with `TTY=none` and opens **zero windows / zero PTYs** in `mux.py`, maps 1 MB private VRAM @ `0x60000000`, writes `"done!\n"` to `/XXX.TXT` on FAT32 Partition 1, unmaps cleanly, and exits `0x70x`.
- **Interactive Multi-Window Keyboard App (`CASE.BIN`, 220 B):**
  - `apps/case.c` reads live keystrokes routed to its own dynamic PTY via `sys->getc()`, swaps ASCII letter case (`a–z` ↔ `A–Z`), supports Backspace/Enter, and prints live into its own window until killed (`kill CASE.BIN` cleanly unblocks `sys->getc()` -> `-1` and closes its window; verified inside the 63-check boot suite and 19-check `--mux-test` suite).
- **Live Producer + Consumer Demo (`PROD.BIN` + `CONS.BIN`):**
  - `PROD.BIN` (`488 B`) and `CONS.BIN` (`496 B`) both open the 64 KB POSIX SHM segment `"ipc0"` at `0x6FF00000`, streaming 1 KB checksummed frames across a 32-slot lock-free atomic ring buffer (`apps/ipc_ring.h`) in separate private ASIDs across Core 0 + Core 1 until killed.
  - Hardware-verified on Waveshare RP2350-PiZero: `spawn PROD.BIN CONS.BIN` returns the prompt immediately, `shm` displays `ipc0 @ 0x6ff00000 (64 KB, REFS=2)` live, `kill PROD.BIN CONS.BIN` stops both cleanly (`cpus=0+1`), `shm rm ipc0` reclaims all frames, and `kill all` stops concurrent multi-app runs with **32/32 SRAM frames free** and **0 SD errors**.
  ```text
  rp2350-arm:/# spawn PROD.BIN CONS.BIN   # prompt returns immediately; PROD & CONS stream live in mux panes!
  rp2350-arm:/# ps                        # inspect running PIDs, dynamic ttys, threads, ASIDs
  rp2350-arm:/# shm                       # inspect live POSIX SHM segments (REFS=2 while running!)
  rp2350-arm:/# kill PROD.BIN CONS.BIN    # kill one or more apps (or `kill 3 4`, or `kill all`)
  rp2350-arm:/# shm rm ipc0               # unlink segment & reclaim SRAM frames / SD swap slots
  ```

## 8.6 Auto-Switching Heterogeneous ARM Cortex-M33 + Hazard3 RISC-V Mode (`hetero` Branch)

RP2350 contains **two physical processor sockets** (`PROC0` and `PROC1`), each switchable at reset between an **Arm Cortex-M33** and a **Hazard3 RV32IMAC** RISC-V core via the OTP `ARCHSEL` register (`0x40120158`, live status readable at `ARCHSEL_STATUS = 0x4012015C`, bit 0 = Core 0, bit 1 = Core 1; `0 = ARM`, `1 = RISC-V`). Writing `ARCHSEL = 0x2` runs **Core 0 as Arm Cortex-M33** and **Core 1 as Hazard3 RISC-V simultaneously** inside the same RP2350 chip, sharing SRAM, QSPI PSRAM, timers, and SIO hardware spinlocks!

In `RP2350-UnixLite` (branch `hetero`), Core 1 **automatically hot-switches live with zero reboot and zero dropped UART/`mux.py` sessions**:

| Active Workload | `ARCHSEL` | Core 0 (`PROC0`) | Core 1 (`PROC1`) |
|---|---|---|---|
| **ARM-only (default at boot)** | `0x0` | Arm Cortex-M33 (`µOS++ IIIe SMP` + Root Kernel) | Arm Cortex-M33 (`µOS++ IIIe SMP`, unpinned `0+1`!) |
| **Any `*-RV.BIN` (`URV3`) running** | `0x2` | Arm Cortex-M33 (Root Kernel + `guest-proxy` + up to 2–3 ARM apps) | **Hazard3 RISC-V** (`rv_sup` cooperative scheduler + up to 4 RV32 apps); offline for µOS++ |
| **Last `*-RV.BIN` exits or is `kill`ed** | `0x0` | Arm Cortex-M33 (`µOS++ IIIe SMP`) | **Auto-restored to Arm Cortex-M33 SMP**, back online for µOS++ |

No thread is ever pinned: every ARM thread keeps `AFF=0+1` throughout, and
the self-test checks this while Core 1 is the guest.

### How Live Zero-Reboot Core 1 Hot-Switching Works

1. **Binary Auto-Detection (`proc_spawn` in `tlb_smmu/tests/rp2350-unix-lite/main.cpp`):**
   - Arm Cortex-M33 PIC binaries carry header magic `UPIC_MAGIC` (`"UPIC"`, `0x43495055`).
   - Hazard3 RISC-V PIC binaries carry header magic `URV3_MAGIC` (`"URV3"`, `0x33565255`).
   - Any `exec` or `spawn` command accepts any mix of ARM and RISC-V binaries seamlessly (up to `kMaxProcs = 4` concurrent processes, e.g., **2× ARM on Core 0 + 2× RISC-V on Core 1**!).
2. **ARM SMP → Hazard3 RISC-V (`core1_enter_guest()`):**
   - Takes Core 1 out of scheduling with the µOS++ CPU hot-plug call `os::rtos::scheduler::cpu_online(1, false)`: an offline CPU runs only its own idle thread, and the thread it was running goes back to the shared ready list for Core 0. No `cpu_affinity()` changes. The caller yields until it runs on Core 0, then kicks Core 1 via `port_smp_ipi(1)` until `current_thread_[1] == os_idle_thread_core[1]` (with an error path if it does not).
   - Disables Core 0 `SIO_IRQ_FIFO_IRQn`, copies the 2,884-byte Hazard3 supervisor (`rv_sup.bin`) into reserved top SRAM **`0x2007E000`–`0x2007FFFF`** (`4 KB` supervisor + `1 KB` `RV_BRIDGE` mailbox at `0x2007F000` + `3 KB` supervisor stack; `unix.ld` sizes `RAM` to `504K`, leaving `8 KB` RV32 + `8 KB` RP2350 Scratch X/Y above `0x2007DFFF`), zeroes `RV_BRIDGE`, writes `ARCHSEL = 0x2`, pulses `PSM_FRCE_OFF.PROC1` (`0x40018004`, bit 24), and performs the RP2350 bootrom 6-word FIFO handshake `{0, 0, 1, 0x2007E000, 0x20080000, 0x2007E200}`.
   - Within ~1 ms, Hazard3 installs its trap vector (`mtvec = 0x2007E000`), locks its PMP virtual-memory trap window, and signals `RV_BRIDGE->sup_alive = 0x52563332 ("RV32")`.
3. **Hazard3 RISC-V → ARM SMP (`core1_leave_guest()` & `tlb_uos_smp_relaunch_core1_arm()`):**
   - When the last RISC-V process exits or is `kill`ed (`g_guest_active_count == 0`), Core 0 sets `RV_BRIDGE->sup_halt_req = 1` and waits for Core 1 to park in `wfi` (`sup_halted = 1`).
   - `tlb_uos_smp_relaunch_core1_arm()` (`tlb_smmu/src/ports/rp2350_uos_smp.cpp`) writes `ARCHSEL = 0x0`, rebuilds `os_idle_thread_core[1]`'s clean ARM exception frame (`reset_context()`, since its `stack_ptr` was cleared to `NULL` while running before reset!), resets Core 1 into `port_smp_secondary_start()`, reinstalls Core 1's Cortex-M33 MPU + DWT and re-enables SIO FIFO IPIs. Then `cpu_online(1, true)` and an IPI put Core 1 back into scheduling.

### Hazard3 RISC-V Virtual Memory, Trap Emulator & Cross-ISA Atomics

- **Locked PMP Window (`rv_sup/rv_entry.S`):** Hazard3 configures two locked M-mode NAPOT PMP entries (`pmpaddr0 = 0x19FFFFFF`, `pmpaddr1 = 0x1FFFFFFF`, `pmpcfg0 = 0x00009F98`): `0x60000000`–`0x6FFFFFFF` is No-Access (synchronous `mcause = 5` Load / `mcause = 7` Store trap **before** hitting AHB5!) while all other addresses remain RWX. Locked PMP entries reset cleanly on `PSM_FRCE_OFF.PROC1`.
- **RV32I + RV32C (+ RV32A Decoder) Trap Emulation (`rv_sup/rv_sup.c`):** Because Hazard3 hardwires `mtval = 0` on RP2350, `rv_trap_handler()` reads the 16-bit or 32-bit instruction at `mepc`, computes `va = regs[rs1] + imm`, and forwards the access over the shared SRAM RPC mailbox (`0x2007F000`) to Core 0's `guest-proxy` thread, which invokes `tlb_space_access()` inside `libtlb_smmu.a`. RISC-V apps therefore transparently inherit **255 MB private ASIDs, 1 GB microSD swap, and the `0x6FF00000` 1 MB POSIX SHM region**!
- **RP2350 Silicon Finding — Cross-ISA Atomics (`sys->atomic_add()`):** On RP2350 rev 3 silicon, executing a raw RISC-V `amoadd.w` instruction directly against a locked-denied PMP region (`0x6FF0000C`) stalls the Hazard3 pipeline instead of raising `mcause = 7`. To provide 100% hardware-coherent ARM ↔ RISC-V atomic RMW inside `0x6FF00000` POSIX SHM (while still keeping raw `lw`/`sw` + `fence` for acquire/release ring indices), `unix_abi.h` exposes `sys->atomic_add(volatile uint32_t* addr, uint32_t delta)`, backed on both ISAs by `tlb_space_amo()` under **RP2350 SIO Spinlock 31** (which also invalidates ARM exclusive monitors for full cross-ISA coherence).
- **Full `unix_api_t` RPC & Dynamic PTY Windows:** Core 1's `g_rv_api` table forwards `puts`, `getc`, `mmap`/`munmap`/`vmalloc`/`vfree`, `shm_open`/`close`/`unlink`, `write_file`/`read_file`, and `atomic_add` to Core 0, so RISC-V apps automatically open their own dynamic `mux.py` terminal windows, accept live keyboard input, write to FAT32, and close cleanly on `kill`. (`thread_create`/`thread_join` return `-1` on RV32; Core 1 runs up to `RV_MAX_TASKS = 4` independent cooperative RV32 processes in round-robin order.)

### Built-In Native Hazard3 RISC-V PIC Apps (`apps_rv/`)

All 8 RISC-V binaries are compiled with `riscv-none-elf-gcc` (`-march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 -fPIC -Os -Tapps_rv/app_rv.ld`) and auto-installed onto FAT32 Partition 1 at boot:

| Binary | Size | Role |
|---|---|---|
| **`H-RV.BIN`** | `556 B` | Maps 4 MB private VRAM (`0x60000000`), tests strided read/write through `libtlb_smmu.a`, writes `/HELLORV.LOG` to FAT32, exits `0x90x` |
| **`PROD-RV.BIN`** | `596 B` | Native RISC-V POSIX SHM producer on `"ipc0"` (`0x6FF00000`) — feeds ARM `CONS.BIN` (or `CONS-RV.BIN`)! |
| **`CONS-RV.BIN`** | `584 B` | Native RISC-V POSIX SHM consumer on `"ipc0"` (`0x6FF00000`) — reads & verifies 1 KB frames from ARM `PROD.BIN` (or `PROD-RV.BIN`) using `sys->atomic_add()`! |
| **`CASE-RV.BIN`** | `280 B` | Interactive keyboard swap-case (`a–z` ↔ `A–Z`) running on Hazard3 RISC-V with its own `mux.py` window! |
| **`VMEM-RV.BIN`** | `584 B` | Infinite-loop 16 MB VRAM allocator forcing live microSD swap-out/swap-in from Hazard3 RISC-V! |
| **`SMP-RV.BIN`** | `832 B` | RV32 port of `SMPAPP.BIN`: two threads verify 8 MB of VRAM; on the RISC-V root they are native µOS++ threads on both cores |
| **`QUIET-RV.BIN`** | `244 B` | Headless app (no terminal) that writes `/XXX.TXT` |
| **`MAT-RV.BIN`** | `7,508 B` | 1000×1000 float SOR ($\omega = 0.8$) solver (4 MB VRAM via `vread`/`vwrite`, libgcc soft-float); runs alongside ARM `MAT-ARM.BIN` (`3,264 B`, 6.4 MB VRAM block LU on hardware FPU) |

### Shell Commands & Hardware-Verified Results (Waveshare RP2350-PiZero, 250 MHz)

```text
rp2350-arm:/# arch                                         # inspect live ARCHSEL_STATUS & switch count
rp2350-arm:/# exec H-RV.BIN                                # auto ARM->RV32 -> writes /HELLORV.LOG -> auto RV32->ARM!
rp2350-arm:/# spawn PROD.BIN CONS-RV.BIN                   # ARM producer -> 0x6FF00000 SHM -> RISC-V consumer!
rp2350-arm:/# spawn PROD-RV.BIN CONS.BIN CASE-RV.BIN       # RISC-V producer -> 0x6FF00000 SHM -> ARM consumer + RV32 keyboard!
rp2350-arm:/# spawn PROD.BIN CONS-RV.BIN CASE.BIN VMEM-RV.BIN  # 2x ARM (Core 0) + 2x RISC-V (Core 1) = 4 live apps!
rp2350-arm:/# ps                                           # shows ARCH (ARM / RV32), TTY, AFF, ASID, CMD
rp2350-arm:/# kill all                                     # stops all 4 apps, closes windows & restores 2x ARM SMP!
```

- **Automated Hardware Verification (`INTERACTIVE=0` / boot self-test): `71/71 PASS` (`0 fail`):**
  - **8 live zero-reboot hot-switches** (`ARM+ARM ↔ ARM+Hazard3`), **5,305 emulated Hazard3 VRAM traps** (`0` unhandled faults), **bidirectional ARM↔RISC-V POSIX SHM IPC** (`PROD.BIN → CONS-RV.BIN` and `PROD-RV.BIN → CONS.BIN`, all checksums `OK`), **4-app mixed run** (`PROD.BIN` + `CASE.BIN` on ARM Core 0 alongside `CONS-RV.BIN` + `VMEM-RV.BIN` on Hazard3 Core 1, `ps` showing `tty1..tty4` live), **interactive keyboard input** verified on both ARM `CASE.BIN` and RISC-V `CASE-RV.BIN`, and **post-switchback 2-core ARM SMP** (`SMPAPP.BIN` running `cpus=0+1` after returning to `ARCHSEL=0x0`), with **338 SD reads / 234 SD writes (`0` errors)** and **32/32 SRAM frames free**.
- **OpenOCD Flashing Note:** If OpenOCD connects while Core 1 is actively running in Hazard3 RISC-V mode (`ARCHSEL=0x2`), both `shell.sh` and `run.sh` automatically reset `ARCHSEL=0` and pulse `PSM_FRCE_OFF.PROC1` via `rp2350.cm0` before `program`, so flashing always succeeds cleanly in either mode.

### Building & Pushing Your Own Hazard3 RISC-V PIC App (`apps_rv/`)

Writing a custom RISC-V app mirrors Section 8.1 — just use `URV3_MAGIC` (from `rv_sup/rv_bridge.h`) and link with `apps_rv/app_rv.ld`:

```c
#include "../rv_sup/rv_bridge.h"
#include "../unix_abi.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = { URV3_MAGIC, 16u, 0u, 0u };

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  (void)arg;
  uint32_t* buf = (uint32_t*)sys->mmap ((void*)0x60000000u, 4u << 20,
                                        U_PROT_RW, U_MAP_ANON | U_MAP_FIXED);
  if (buf == U_MAP_FAILED)
    return -1;
  buf[0] = 0x12345678u;
  buf[(1u << 20) - 1u] = 0x87654321u;
  int ok = (buf[0] == 0x12345678u && buf[(1u << 20) - 1u] == 0x87654321u);
  sys->munmap (buf, 4u << 20);
  return ok ? 0 : -2;
}
```

```sh
cd tlb_smmu/tests/rp2350-unix-lite
RV_CC=riscv-none-elf-gcc
RV_OBJCOPY=riscv-none-elf-objcopy

$RV_CC -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 -fPIC -Os \
  -ffreestanding -nostdlib -Wall -Wextra -std=gnu11 \
  apps_rv/myrv.c -Tapps_rv/app_rv.ld -nostdlib -Wl,--build-id=none \
  -Wl,--no-warn-rwx-segments -o myrv.elf
$RV_OBJCOPY -O binary myrv.elf MYRV-RV.BIN
./shell.sh --push MYRV-RV.BIN     # uploads to FAT32 over UART0 & stays in shell!
# rp2350-arm:/# exec MYRV-RV.BIN      # auto-switches Core 1 ARM -> Hazard3 -> ARM!
```

**RV32 PIC rules:** Keep binary `<= 8,192 B` (link with `-lgcc` if using `float`); use `sys->atomic_add()` for cross-ISA atomic RMW inside `0x60000000`–`0x6FFFFFFF`; use `sys->vread()`/`sys->vwrite()` for bulk block transfers; yield cooperatively in loops (`sys->sleep_ms()` / `sys->yield()` / `sys->getc()`) so multiple guest apps share Core 1 smoothly.

## 8.7 RISC-V Root: One OS, Two Roots (`hetero-mixt` Branch)

Branch `hetero-mixt` adds the mirror image of §8.6: **2× Hazard3 RV32 µOS++
SMP as the root**, running RISC-V apps natively and ARM apps by switching
Core 1 to Cortex-M33. It is **the same OS**, not a port: the RISC-V root
compiles the very same `rp2350-unix-lite/main.cpp` (same shell and
commands, prompt `rp2350-riscv:/# ` instead of `rp2350-arm:/# `, 16-app FAT32
set including the two 1000×1000 float solvers, `mux.py` protocol and 71-check
boot self-test), against the same µOS++ IIIe SMP kernel sources plus the
`micro-os-plus-iii-riscv` port and `libtlb_smmu_rv.a`. No thread is pinned
on either root. See `docs/TLB-SMMU-MIXT.md` for the full plain-English guide.

```sh
cd tlb_smmu/tests/rp2350-unix-mixt
./shell.sh --root arm            # build + flash the ARM root, open the shell
./shell.sh --root riscv          # build + flash the RISC-V root, open the shell
./shell.sh --root riscv --mux    # ... and the split-screen TUI (Section 8.4)
./shell.sh --root riscv --pty    # ... and Linux PTYs
./shell.sh --mux                 # attach the TUI to the running board (either root)
```

| | ARM root | RISC-V root |
|---|---|---|
| Kernel | µOS++ IIIe SMP, 2× Cortex-M33, from SRAM | µOS++ IIIe SMP, 2× Hazard3 RV32, from XIP flash |
| `ARCHSEL` native / with guest | `0x0` / `0x2` | `0x3` / `0x1` |
| Native apps | `UPIC` (`HELLO.BIN` ...) | `URV3` (`H-RV.BIN` ...) |
| Guest apps on Core 1 | `URV3`, via `rv_sup` at `0x2007E000` (2,884 B) | `UPIC`, via `arm_sup` at `0x2007C000` (4,044 B) |
| IPI | SIO FIFO IRQ | CLINT `msip` |
| Build | `root-arm/Makefile` → `rp2350-unix-lite` | `root-rv/Makefile` (same `main.cpp`) |

**What `ROOT_RV` (`__riscv`) changes in `main.cpp`:** only the ISA plumbing
— headers, barriers (`dmb`/`dsb; isb` vs `fence`/`fence.i`), the Thumb entry
bit, the Core 1 bootrom launch (`sev` vs `h3_unblock()`), and which guest is
loaded (`GUEST_SUP_BIN`, `ARCHSEL_GUEST`, `GUEST_SUP_MAGIC`). The ARM root
masks Core 0's SIO FIFO IRQ during the guest launch; the RISC-V root does not
need to. The tests name apps by role (`N_*` native, `G_*` guest), so the same
test sequence runs RISC-V apps natively and ARM apps as guests on the
RISC-V root. The guest mailbox (`rv_bridge.h` / `guest_bridge.h`) is shared,
including `VMEM_LR`/`VMEM_SC` for the ARM guest's `LDREX`/`STREX`.

**RISC-V root details found on hardware:**

- **Hazard3 cycle counter:** `mcountinhibit` (CSR `0x320`) resets with
  `mcycle` stopped (pico-sdk's crt0 clears it; µOS++ did not), so every
  `app_cycles()` timeout waited forever and the boot hung in `tlb_sd_init()`.
  The RISC-V port now clears it on both harts.
- **Init order:** the RISC-V root runs from XIP flash, so it brings up PSRAM
  (QMI) and the SD swap before launching Core 1; the ARM root (in SRAM)
  launches Core 1 first.
- **XV-Link USB-UART probe (`0416:5951`) ring-buffer reset:** if >1 KB arrives while `/dev/ttyACMx` is closed, XV-Link's internal 1 KB CDC-ACM ring wraps and lags by 1 KB because Linux `cdc_acm` skips `SET_LINE_CODING` when reopening at the cached baud rate (`115200`). `mux.py`, `term.py`, and `xfer.py` now bounce `9600 → 115200` on open (plus a 2 s `INTERACTIVE=1` startup pause in `main.cpp` and `/dev/serial/by-id/*XV-Link*` auto-detection in `shell.sh`) so serial output starts at 0-byte lag every time (see `docs/TLB-SMMU-MIXT.md` §6.5.8).
- **Flashing:** both roots are flashed through the Arm DAP. After
  `reset run` a RISC-V image takes the Cortex-M33 debug ports away and
  OpenOCD exits with `[rp2350.cm1] DP initialisation failed` although the
  image was programmed; `shell.sh` judges success by `Verified OK`.

**Verification (Waveshare RP2350-PiZero, 250 MHz):** ARM root **`71/71 PASS`**
(UART0 & SWD) and RISC-V root **`71/71 PASS`** (UART0), `32/32` frames free and
`0` SD errors across **SPI1 25 / 31.25 / 41.66 MHz** and **native RP2350 PIO0
4-bit SDIO 25 / 41.66 MHz**. With the default **2-tier swap (`TLB_SWAP_TIERED`:
7 MB QSPI PSRAM @ 62.5 MHz fast tier + 1 GB microSD cold spill)**:

- **Boot self-test:** **~6.1 s** (ARM) / **~5.5 s** (RISC-V), down from ~40 s on SD-only swap (`0` SD swap traffic during boot).
- **`sdbench` (64 × 4 KB = 256 KB write/read + word verify, `err=0 bad=0`):**
  - **PSRAM fast tier (auto-tuned 125.0 MHz QMI + RP2350 32-bit DMA CH0):** **71 µs wr (`56.3 MB/s`) / 89 µs rd (`44.9 MB/s`)** on ARM (`2.8–2.9×` over 62.5 MHz CPU memcpy); **74 µs wr (`54.1 MB/s`) / 92 µs rd (`43.5 MB/s`)** on RISC-V (`3.7–3.9×` over 62.5 MHz CPU memcpy!).
  - SPI1 microSD (default `41.66 MHz`): `1,563 → 2,528 KB/s` wr and `2,233 → 3,442 KB/s` rd (`25 → 41.66 MHz`, ARM & RISC-V).
  - **PIO0 4-bit SDIO @ 41.66 MHz (opt-in `--sdio --sd-mhz 42`):** **`4,932 KB/s` rd (`811 µs/page`, `2.21×` vs SPI1 25 MHz)** & `2,097–2,760 KB/s` wr on ARM; **`4,314 KB/s` rd (`927 µs/page`) & `2,704 KB/s` wr (`1,479 µs/page`)** on RISC-V.
- **1000×1000 float solvers (ARM root, 125 MHz PSRAM DMA):** `MAT-RV.BIN` (4.0 MB) finishes in **13.44 s** (`max|x-x_true| = 4.172e-06`, 100% PSRAM), `MAT-ARM.BIN` (6.4 MB) finishes in **23.63 s** (`max|x-x_true| = 4.768e-06`, 100% PSRAM, `30%` faster than 62.5 MHz memcpy), and concurrent `spawn MAT-ARM.BIN MAT-RV.BIN` (10.4 MB) automatically spills pages above 7 MB to microSD (`8,090 rd / 809 wr`, `0 err`, `32/32` frames free after `kill all`). See `docs/TLB-SMMU-MIXT.md` §6.6 for the full tables and build flags. The RISC-V root cannot be read over SWD with the xPack OpenOCD (no RISC-V debug over the Arm DAP), so its verdict comes from the UART.

## 8.8 Full Memory Capacity Breakdown & Git Branch Roadmap

### Complete Virtual Memory & Physical Backing Summary (ARM + RISC-V)

| Layer / Resource | Address / Size | Shared / Isolated | Notes |
|---|---|---|---|
| **Private Virtual Space** | `0x60000000`–`0x6FEFFFFF` (**255 MB** / process) | Isolated per process (unique **ASID `1..65535`**) | Identical API & backing for ARM and Hazard3 RISC-V apps |
| **Global POSIX SHM IPC** | `0x6FF00000`–`0x6FFFFFFF` (**1 MB**, **ASID `0`**) | Shared across **all** ARM & RISC-V apps + kernel | Up to `TLB_MAX_SHM = 16` named segments, 4 KB trailing guard each |
| **PSRAM L2 Page-Table Pool** | `0x11000000`, `256 × 2 KB = 512 KB` (`0 B` SRAM) | Pooled across all active spaces | `256 MB` of concurrently touched 1 MB L1 regions (`cfg.nl2_tables` expandable to `1,024` = 2 MB PSRAM = **1 GB**) |
| **SRAM Hot Frame Pool** | `128 KB` (`32 × 4 KB` frames) | Dynamically shared (Clock LRU eviction) | Resident hot working set for kernel, ARM apps, RV32 apps, and SHM |
| **PSRAM Fast Swap Tier (`TLB_SWAP_TIERED`)** | `0x15100000`–`0x157FFFFF` (`7 MiB` = `1,792 × 4 KB` slots @ auto-tuned **125 MHz** QSPI + **32-bit DMA CH0**) | Shared fast swap tier (allocated before SD) | `backend_tiered.c` + `backend_memory.c`: **56.3 MB/s wr / 44.9 MB/s rd** (ARM), **54.1 / 43.5 MB/s** (RV32); auto-falls back to SD-only if no PSRAM |
| **microSD Cold Swap (Part 2)** | `1,023.75 MiB` (`262,080 × 4 KB` slots) | Shared cold spill store (cleaned on boot) | MBR type `0x82`: `SPI1` (`25–41.66 MHz`, up to `3.45 MB/s` rd) or `PIO0` 4-bit SDIO (`25–41.66 MHz`, up to `4.93 MB/s` rd) + 256 KB `sdbench`/persistent tail |
| **RP2350 520 KB SRAM Map (`RP2350-UnixLite`)** | `0x20000000`–`0x2007DFFF` (`504 KB`) + `0x2007E000`–`0x2007FFFF` (`8 KB` RV32 sup/mailbox/stack) + `0x20080000`–`0x20081FFF` (`8 KB` Scratch X/Y) | Shared SRAM across Core 0 + Core 1 | `367.2 KB` used (`INTERACTIVE=0`) / `369.1 KB` (`INTERACTIVE=1`) out of `504 KB` |
| **RISC-V root SRAM Map** | `0x20000000`–`0x2007BFFF` (`496 KB`, kernel text in XIP flash) + `0x2007C000`–`0x2007EFFF` (`12 KB` ARM guest `arm_sup`) + `0x2007F000` mailbox | Shared SRAM across Core 0 + Core 1 | `.data` `21.1 KB` + `.bss` `336.8 KB` (+ `16 KB` stacks); `.text` `48.8 KB` in flash |

### Repository Git Branches

| Branch | Milestone | Highlights |
|---|---|---|
| **`main`** | Baseline (`93a4739`) | Core `smmu/`, all Pico 2 & Pi-Zero PSRAM/SD-swap/SMP matrix suites, `libtlb_smmu.a`, and initial `RP2350-UnixLite` |
| **`mux`** | Multi-Window & SHM (`53b11f7`) | 4-slot unpinned SMP (`AFF=0+1`), `SMPAPP.BIN`, SD-only GP5 LED, dynamic per-app PTYs (`mux.py`), bidirectional keyboard (`CASE.BIN`), headless `QUIET.BIN`, 1 MB POSIX SHM (`PROD`/`CONS`), non-blocking `exec`/`spawn` + `kill` |
| **`hetero`** | Heterogeneous ARM + RISC-V | Zero-reboot Core 1 auto-switching (`ARM+ARM ↔ ARM+Hazard3`), 2,848 B RV32 supervisor + `0x2007F000` RPC bridge, 5 `*-RV.BIN` apps, `arch` command, cross-ISA `sys->atomic_add()`, **63/63 PASS** |
| **`hetero-mixt`** *(current)* | One OS, two roots + 125 MHz PSRAM DMA & PIO SDIO | RISC-V root from the same `main.cpp` (`./shell.sh --root arm\|riscv`), 4,044 B ARM guest supervisor, unpinned SMP (`cpu_online()` + wake placement), 27 syscalls (`vread`/`vwrite`), 16 apps incl. 1000×1000 float solvers (`MAT-ARM`/`MAT-RV`: **23.6 s / 13.4 s**), **2-tier 7 MB PSRAM DMA @ 125 MHz (56/45 MB/s) + 1 GB SD swap (`TLB_SWAP_TIERED`)**, **SPI1 41.66 MHz default & opt-in PIO0 4-bit SDIO (`4.93 MB/s` rd)**, XV-Link CDC ring reset, `sdbench`, **71/71 PASS on both roots** (`docs/TLB-SMMU-MIXT.md`) |
