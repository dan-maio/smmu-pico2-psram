---
title: "A Software MMU for the Cortex-M33"
subtitle: "Analysis and design for STM32H52x/H56x, RP2350 (Pico 2) and µOS++ IIIe SMP"
date: "14 December 2026"
---

# 1. Summary

The Arm Cortex-M33 has no MMU. It has an MPU, which can **protect** memory
but can never **translate** an address. This document looks at whether useful
virtual memory can be built in software on top of the MPU. It covers the
target chips (STM32H52x/H56x and the RP2350 on the Raspberry Pi Pico 2), and
how such a "software MMU" would work with the µOS++ IIIe SMP kernel.

The main conclusions are:

1. **It can be done, transparently.** If two MPU regions overlap, the
   Cortex-M33 faults on *every* access to the overlap, from privileged and
   unprivileged code alike. The fault is precise and reports the address. A
   fault handler can then decode the instruction, look the address up in a
   page table, perform the access on a real page of RAM, and resume. Ordinary
   C code reads and writes "virtual" addresses without knowing it.
2. **It is slow for every single access.** The MPU cannot redirect an
   address, so even a page that is already in RAM must be emulated. Measured
   on an RP2350B at 150 MHz: about 300 cycles (**2.0 to 2.1 µs**) in the
   minimal benchmark and **2.4 µs** (357 cycles) in the complete library with
   its fast path, about 75 to 90 times a native SRAM loop and about 4 to 6
   times an uncached PSRAM read (section 9). At 250 MHz (experimental
   overclock), a resident emulated load drops to **1.44 µs** in the full
   library (**0.92 to 1.19 µs** in the minimal benchmark).
3. **So the useful design is a hybrid.** Hot data is accessed natively, in
   SRAM or PSRAM, protected by per-thread MPU regions. The software MMU is used
   for data that is cold, sparse, large, copy-on-write, or being debugged.
   Bulk processing "pins" a page and works on it at native speed.
4. **Flash must not be used as swap.** Writing flash is slow (about 50 ms per
   4 KB sector on SPI NOR), wears it out, and on the RP2350 stops all code and
   PSRAM access while it happens. PSRAM (8 MB on RP2350B boards) is the right
   swap device. Flash is used only as a read-only source of pages.
5. **It fits µOS++ without changing the kernel.** Threads stay privileged,
   the kernel API keeps working, and the address space of a thread is looked
   up when a fault happens, so no context-switch hook is needed for the
   software MMU itself. The native protection tier (per-thread MPU regions)
   does need a small hook in the Cortex-M port.
6. **SMP is simple.** All page tables are changed and used under one lock, and
   no translation is cached anywhere, so there is no "TLB shootdown" between
   cores. A permission change takes effect on both cores at once.

The key timings, full-library scenarios, and three real-application suites have
been **measured** on real hardware:

- **Pi-Zero RP2350B** (16 MB flash, 8 MB PSRAM, microSD slot) at 150 MHz and
  250 MHz with 1 KB and 4 KB pages: micro-benchmarks (`bench/rp2350-pizero/`,
  section 9.1), core verification (`tests/rp2350-pizero/`, section 9.6), the
  PSRAM-backed real-app suite (`tests/rp2350-pizero-app/`, see
  `docs/RP2350-PIZERO-APP.md`), the **1 GB microSD SPI1 swap & persistent
  `mmap` suite** (`tests/rp2350-pizero-sdswap/`), the single-core out-of-core
  **blocked 1500 × 1500 `double` linear solver** (`tests/rp2350-pizero-sdmat/`,
  17.58 MiB), and the **dual-core µOS++ IIIe SMP + `smmu` 1500 × 1500 solver**
  (`tests/rp2350-pizero-smp-sdmat/`, both soft-FP `double` in 9m 47s and
  hardware-FPU `float` in 2m 32s; see `docs/RP2350-PIZERO-SDSWAP.md`).
- **Standard Raspberry Pi Pico 2** (RP2350A, 4 MB flash, 520 KB SRAM, **no
  PSRAM**, `swap = NULL`) at 150 MHz and 250 MHz (`tests/rp2350-pico2-app/`,
  see `docs/PICO2-STANDARD-APP.md`).
- **Standalone Linux-style `libtlb_smmu.a` & `RP2350-UnixLite`** (`tlb_smmu/`,
  see `docs/TLB-SMMU.md`): 256 MB 2-level page tables (255 MB private + 1 MB
  POSIX named SHM IPC @ `0x6FF00000`), 32-entry per-core ASID Soft-TLB,
  `tlb_smmu/tests/rp2350-smp-demo/` (**42/42 PASS**), and
  `tlb_smmu/tests/rp2350-unix-lite/` — a native 250 MHz multitasking OS with
  FAT32 + 1 GB microSD swap, dynamic PIC loader, dynamic per-app PTY mux
  (`mux.py`), bidirectional multi-window keyboard input, and **auto-switching
  heterogeneous ARM Cortex-M33 + Hazard3 RISC-V** mode, built as one OS for
  an ARM root or a RISC-V root (**71/71 PASS on each**, including two
  1000×1000 float linear solvers).

All measurements confirm the first estimates at their lower end. Figures for
the STM32H5, and the flash write figures, remain estimates from datasheets.

# 2. MMU and MPU: what is missing

A **memory management unit (MMU)**, as in a Cortex-A or a PC processor, does
two jobs:

- **Translation.** The program uses virtual addresses. The MMU looks each one
  up in a page table (with a cache of recent lookups, the TLB) and sends a
  different physical address to the memory. This is what makes separate
  address spaces, demand paging, swapping and copy-on-write possible.
- **Protection.** Each page has permissions (read, write, execute, user or
  kernel). A forbidden access raises a fault.

A **memory protection unit (MPU)**, as in the Cortex-M33, does only the second
job, and only for a few large regions:

| Feature | Cortex-A MMU | Cortex-M33 MPU (PMSAv8) |
|---|---|---|
| Address translation | Yes, per page | **No** |
| Granularity | 4 KB pages | 32-byte aligned base and limit, any size |
| Number of entries | Thousands (page tables in RAM) | 8 to 16 regions in registers |
| Permissions | Read/write/execute, user/kernel | Read-only or read/write, privileged-only or any, execute-never |
| "No access" setting | Yes | **No** (an access outside every region is a fault for unprivileged code; privileged code can be given a background map) |
| Fault on access | Precise, restartable | Precise (MemManage), reports the address in MMFAR |

The difference, drawn:

```
  With an MMU (Cortex-A)                With an MPU (Cortex-M33)

  CPU: load 0x60001234                  CPU: load 0x60001234
        |                                     |
        v                                     v
  +-------------+   page table          +-------------+
  |    MMU      |   says: page 0x60001  |    MPU      |  checks only:
  | translate + |   -> frame 0x20007    |  check only |  "is this address
  |   check     |                       |             |   allowed?"
  +-------------+                       +-------------+
        |                                     |
        v                                     v
  memory sees 0x20007234                memory sees 0x60001234
  (a different address)                 (always the same address)
```

Translation is the missing part, and nothing in the MPU can replace it. The
only way to get the effect of translation is to **trap the access and do it
in software**:

```
  CPU: load 0x60001234
        |
        v
  +-------------+   forbidden    +-----------------------------------+
  |    MPU      |--------------->| fault handler (software MMU)      |
  +-------------+    fault       |  page table: 0x60001 -> 0x20007   |
                                 |  reads 0x20007234 itself          |
                                 |  puts the value in the register   |
                                 |  resumes after the instruction    |
                                 +-----------------------------------+
```

## 2.1 The Cortex-M33 MPU in more detail

The ARMv8-M MPU (called PMSAv8) describes each region with two registers:

- `MPU_RBAR`: the base address (bits 31:5), the access permissions (`AP`),
  shareability, and execute-never (`XN`).
- `MPU_RLAR`: the limit address (bits 31:5), the index of a memory attribute
  in `MPU_MAIR0/1` (cacheable, device, and so on), and an enable bit.

`MPU_CTRL` turns the MPU on. Its `PRIVDEFENA` bit gives privileged code the
default memory map wherever no region matches. With `PRIVDEFENA` set, a
privileged kernel can run with only a few regions programmed.

When TrustZone is used, there are two separate MPUs: one for the Secure state
and one for the Non-secure state.

## 2.2 The rule that makes a software MMU possible

The ARMv8-M Architecture Reference Manual (DDI0553B, rule `RLLLP`) says:

> Any MPU check performed for a load, store or instruction fetch transaction
> will generate a precise MemManage Fault if any of the following is true:
>
> - The address accessed by the load, store or instruction fetch transaction
>   matches more than one MPU region.
> - ...

This is different from the older ARMv7-M MPU, where the highest-numbered
region simply won. On ARMv8-M, **an address covered by two enabled regions
cannot be accessed by anyone**: not by unprivileged code, and not by
privileged code either. (The `PRIVDEFENA` background map does not help,
because the address *does* match regions, just too many of them.)

So two MPU regions programmed over the same address range give a **trap
window**:

```
  0x60000000 +---------------------------+
             | MPU region N    (XN)      |  both regions cover the
             | MPU region N+1  (XN)      |  same range: every load or
             |                           |  store here faults, from
             |      virtual window       |  thread or handler mode,
             |      (e.g. 1 to 16 MB)    |  privileged or not
  0x60FFFFFF +---------------------------+
```

Nothing physical needs to exist at those addresses. The fault happens before
any bus access, and the handler never touches the window itself.

This costs two of the 8 (or 12, or 16) MPU regions. The rest stay free for
the operating system. A typical MPU layout on an RP2350:

```
  region  covers                         purpose
  ------  -----------------------------  ---------------------------------
    0     thread stack (switched)        tier A: native, protected
    1     thread data in SRAM (switched) tier A
    2     thread heap in PSRAM (switched)tier A
    3     shared area                    tier A
    4     stack guard (switched)         overflow detection
    5     (free)
    6     0x60000000 - 0x60FFFFFF        trap window, copy 1  } software
    7     0x60000000 - 0x60FFFFFF        trap window, copy 2  } MMU
  background map (PRIVDEFENA = 1): everything else, for privileged code
```

## 2.3 How the fault reaches the handler

- A load or store to the window raises a **MemManage fault**. The status
  register `CFSR.MMFSR` reports `DACCVIOL` (data access violation) and
  `MMARVALID`, and `MMFAR` holds the faulting address.
- The fault is **precise**: the instruction has not executed, the stacked PC
  points at it, and no register has changed. The instruction can therefore be
  either emulated (then skipped) or restarted later.
- If the MemManage fault cannot be taken at the current priority (code
  running with `PRIMASK` set, with `BASEPRI` masking it, or in a handler of
  equal or higher priority), it **escalates to a HardFault**. The status bits
  are still set, plus `HFSR.FORCED`. The software MMU must therefore also
  look at HardFaults. This matters for µOS++, whose critical sections use
  `PRIMASK`.
- Instruction fetches from the window raise `IACCVIOL`. **Code cannot run
  from the window**: there is no way to emulate instruction fetch.

# 3. The target hardware

## 3.1 STM32H52x/H53x and STM32H56x/H57x

These are single-core Cortex-M33 chips at up to 250 MHz (reference manual
RM0481).

| Item | STM32H523/H533 | STM32H562/H563 |
|---|---|---|
| SRAM | 272 KB (SRAM1 128 KB, SRAM2 80 KB, SRAM3 64 KB) | 640 KB (SRAM1 256 KB, SRAM2 64 KB, SRAM3 320 KB) |
| Flash | up to 512 KB | up to 2 MB, two banks |
| Flash sector | 8 KB | 8 KB |
| MPU regions | 8 Non-secure, 12 Secure | 8 Non-secure, 12 Secure |
| External memory | OCTOSPI, FMC (package dependent) | OCTOSPI1 at 0x90000000, FMC |
| Address remap | ICACHE, 4 regions | ICACHE, 4 regions |

Boards at hand: the WeAct STM32H5 64-pin board (STM32H562RGT6) and 100-pin
board (STM32H562VGT6), and the STM32H533 Nucleo used by µOS++. None of them
has external PSRAM fitted.

**Flash endurance.** The main flash is rated for about 10 000 erase cycles.
Up to 48 KB per bank can be used as a "high-cycle data" area rated for
100 000 cycles. Erasing or programming one bank stalls reads from that bank.

**ICACHE remapping: a little real translation.** The instruction cache of the
STM32H5 can remap up to four regions of external memory (OCTOSPI or FMC,
2 MB to 128 MB each) into the code area, so code in external memory runs
through the fast code bus. This is real hardware address translation, but it
is very coarse: four large, fixed regions, external memory only. It is useful
for running code from external flash, not for paging.

## 3.2 RP2350 (Raspberry Pi Pico 2, RP2350B boards)

The RP2350 has **two Cortex-M33 cores** (and two Hazard3 RISC-V cores — not
used by `smmu/` below, and later enabled live on Core 1 via `ARCHSEL`
hot-switching in `tlb_smmu/tests/rp2350-unix-lite/`, see `docs/TLB-SMMU.md`
§8.6). The default clock is 150 MHz.

| Item | RP2350 |
|---|---|
| SRAM | 520 KB at 0x20000000 |
| Flash | external QSPI NOR, up to 16 MB, at 0x10000000 (chip select 0) |
| PSRAM | optional, external QSPI, at 0x11000000 (chip select 1); 8 MB on RP2350B boards used here |
| XIP cache | 16 KB, shared by flash and PSRAM |
| MPU regions | 8 per security state (`MPU_TYPE.DREGION` = 8) |
| Hardware spinlocks | 32, in the SIO block |
| Address translation | QMI `ATRANS0..7` |

The RP2350 address map, with the trap window added:

```
  0x00000000  +----------------------+  boot ROM
  0x10000000  +----------------------+  XIP flash, chip select 0, 16 MB
              |  code, read-only     |  (ATRANS0..3: four 4 MB windows)
              |  asset images        |
  0x11000000  +----------------------+  XIP PSRAM, chip select 1, 8 MB
              |  tier A heaps        |  (ATRANS4..7)
              |  swap area           |
  0x13FFC000  +----------------------+  XIP cache as SRAM (16 KB)
  0x20000000  +----------------------+  SRAM, 520 KB
              |  kernel, stacks      |
              |  page frames         |
  0x20082000  +----------------------+
  0x40000000  +----------------------+  peripherals
  0x60000000  +======================+  TRAP WINDOW (nothing physical)
              |  virtual pages       |  two overlapping MPU regions
  0x60FFFFFF  +======================+
  0xD0000000  +----------------------+  SIO (core id, spinlocks, FIFOs)
  0xE0000000  +----------------------+  private peripheral bus (MPU, NVIC)
```

**Flash and PSRAM share one bus.** Both are reached through the same QSPI
memory interface (QMI). While the flash is being erased or programmed, it
cannot be read, so the XIP window must be switched off. In practice this
means no code from flash and no PSRAM access on either core until the
operation ends. The Pico SDK runs flash writes with both cores parked for
this reason.

**QMI ATRANS: a little real translation.** The QMI has eight address
translation registers. `ATRANS0..3` cover the four 4 MB windows of chip
select 0 (flash), and `ATRANS4..7` the four windows of chip select 1 (PSRAM).
Each one gives a physical base and a size, both in 4 KB units. Its intended
use is running one of two firmware images from the same addresses (A/B
updates). Like the STM32 remap, it is real but coarse: eight segments, not
pages, and after a change the XIP cache must be flushed. It can relocate a
whole segment of PSRAM at native speed; it cannot do demand paging.

The µOS++ suite already supports this chip on the `cortexm-pico2` and
`cortexm-pico2-rp2350b-psram` platforms, including PSRAM start-up and the
dual-core SMP scheduler.

## 3.3 QEMU

QEMU emulates two suitable boards:

- `mps2-an505`: one Cortex-M33 (SSE-200 based), used as `pico2-1cpu` in
  µOS++.
- `mps2-an521`: **two** Cortex-M33 cores, used as `2xcortex-m33`, the µOS++
  SMP test platform.

QEMU implements the ARMv8-M MPU, including the "more than one region" rule,
so the trap window works there. It is good for testing correctness and SMP
behaviour, but its timing means nothing.

# 4. The options

Before choosing, here are the ways "MMU-like" behaviour can be had on a
Cortex-M33.

## Option A: explicit access functions

Data in "virtual memory" is never touched through pointers. Code calls
functions such as `vm_read32(addr)` or `vm_get_page(addr)`.

- Good: simple, fast enough, no faults, no instruction decoding.
- Bad: not transparent. Existing code, libraries (`memcpy`, `qsort`,
  `printf`) and data structures with pointers cannot use it.

## Option B: trap and emulate (the software MMU)

Accesses to the trap window fault, and the fault handler performs them, as
described in section 2.

- Good: transparent. Normal C code, the C library, pointers into the window,
  even atomic operations work. Full demand paging, copy-on-write, separate
  address spaces, fine-grained permissions.
- Bad: every access costs a fault, about 150 to 300 times slower than SRAM.
  Code cannot run from the window. Stacks cannot live there.

## Option C: position-independent code

Code is compiled so that it can run at any address, with data reached
through a base register (`-fpic -msingle-pic-base`). This gives relocation
of whole programs, not paging. It is what some loaders and "app" systems on
microcontrollers use. It does not help with data larger than RAM.

## Option D: MPU protection domains

Each thread gets its own set of MPU regions (its stack, its data, shared
areas), reprogrammed on every context switch. No translation, but real
isolation at native speed, and stack overflow detection with guard regions.

- Good: zero cost per access, a small cost per context switch.
- Bad: only protection; a handful of regions per thread; each region must be
  32-byte aligned.

## Option E: the hardware remappers

STM32H5 ICACHE remap and RP2350 QMI `ATRANS` relocate a few large blocks of
external memory at native speed. Useful for A/B firmware images or to place a
block of PSRAM at a fixed address. Not usable for paging.

## The choice

None of these alone is enough. The design combines **B** (the software MMU)
for the features only translation can give, **D** (MPU domains) for fast,
protected access to hot data, and the **pin** operation of A for bulk work.
Option E stays available for special cases. This is the "hybrid" of
section 9.

# 5. The software MMU in detail

The parts, and how they connect:

```
   thread T1             thread T2             any thread
   space "T1"            space "T2"            global space
  +-----------+         +-----------+         +-----------+
  | mappings  |         | mappings  |         | mappings  |
  | page table|         | page table|         | page table|
  +-----+-----+         +-----+-----+         +-----+-----+
        |   0x60000000 means different data         |
        |   in T1 and in T2; the global space       |
        |   fills the gaps of both                  |
        v                     v                     v
  +-------------------------------------------------------+
  |  frame pool in SRAM:  [f0][f1][f2][f3] ... [fN]       |
  |  each frame: owner space, page, pin count             |
  +-------------------------------------------------------+
        |  page-in ^                       | page-out
        |          |                       v
  +-----------+  +---------------+  +----------------------+
  | zeros     |  | flash image   |  | swap: PSRAM          |
  | (anon)    |  | (copy, r/o)   |  | backend: file, SD... |
  +-----------+  +---------------+  +----------------------+
```

## 5.1 The virtual window and pages

- The window is a fixed range of addresses with nothing behind it, for
  example `0x60000000` to `0x60FFFFFF` (16 MB). The address must be unused on
  the chip: on the STM32H5, check that it does not collide with an FMC bank
  in use; on the RP2350 and in QEMU, `0x60000000` is unused.
- How an address is split, with 4 KB pages:

  ```
    virtual address 0x6001 2345
    = window base 0x6000 0000 + offset 0x0001 2345
                                       |        |
                     page number 0x12 -+        +- offset in page 0x345
    page table[0x12] = frame 7  ->  physical = frames + 7 * 4096 + 0x345
  ```

- The window is divided into **pages** of 1 KB or 4 KB. Smaller pages waste
  less RAM and are faster to copy; larger pages need fewer page table entries
  and fewer page-ins for sequential data. 4 KB matches the flash sector and
  the `ATRANS` unit; 1 KB suits the small SRAM of the STM32H523.
- Physical RAM for pages comes from a **frame pool**: a block of SRAM set
  aside, for example 64 KB or 128 KB.

## 5.2 Address spaces

- An **address space** is a page table plus a short list of **mappings**.
  Each thread can have its own; the same virtual address then holds
  different data in different threads.
- There is one **global space**, shared by everybody. If the current space
  has no mapping at an address, the global space is tried. This is how data
  is shared between threads and cores.
- On bare metal, the current space of each core is set with
  `smmu_activate()`. Under µOS++, the fault handler asks the RTOS which thread
  runs on this core and uses that thread's space (section 7).

## 5.3 Mappings

A mapping is a range of the window with permissions (read, read/write) and a
kind:

| Kind | First touch | When the page is written | When evicted |
|---|---|---|---|
| **Anonymous** | page is filled with zeros | page becomes dirty | dirty: written to swap; clean: dropped |
| **Copy** (from a memory image, typically flash) | page is copied from the image | page becomes a private dirty copy (copy-on-write) | dirty: written to swap; clean: dropped (it can be copied again) |
| **Backend** (a file, a partition, an external RAM) | page is read from the backend | page becomes dirty | dirty: written back to the backend |

An example of one thread's space:

```
  0x60000000 +--------------------+
             | anon, read/write   |  256 KB work buffer, zero on demand
  0x60040000 +--------------------+
             | (unmapped)         |  guard gap: any access is caught
  0x60041000 +--------------------+
             | copy of flash font |  1 MB, read-only, paged from flash
  0x60141000 +--------------------+
             | (unmapped)         |
  0x60200000 +--------------------+
             | backend: log file  |  512 KB, written back to SD card
  0x60280000 +--------------------+
```

Mappings can be created, removed and given new permissions at any time.
Permissions are checked on every access, since every access goes through the
handler. A change of permissions therefore applies at once, everywhere.

## 5.4 The page table and frames

- One page table entry (`smmu_pte_t`, **8 bytes**) per page of the window:
  `uint16_t frame` (present frame index), `uint8_t flags` (**present**,
  **accessed**, **dirty**), `uint8_t pad`, and `uint32_t slot` (1-based swap
  slot index supporting up to **`SMMU_MAX_SWAP_SLOTS = 262,144` slots**, i.e.,
  **1 GB of swap at 4 KB pages**, allocated via a circular `swap_hand` rover).
- With an 8 MB window and 4 KB pages, that is 2,048 entries (**16 KB** per
  address space); with a 32 MB window and 4 KB pages, 8,192 entries (**64 KB**
  per space, as used in `tests/rp2350-pizero-sdswap/`). A smaller window, or a
  two-level table, reduces this; 1 MB per thread needs only 256 entries (2 KB).
- Each frame records which space and page it holds, and a **pin count**.
  Pinned frames are never evicted.

## 5.5 Replacement

When no frame is free, a victim is chosen with the **clock** algorithm (also
called "second chance"): a hand moves round the frames; a page with the
accessed flag set gets the flag cleared and is skipped once; the first page
without the flag is evicted. Because every access goes through the handler,
the accessed and dirty flags are exact, which real MMUs do not always give.

The life of a page:

```
                        first touch
   +-------------+   (zero / copy / read)   +----------------+
   | not present |------------------------->| present, clean |
   | no copy     |                          +----------------+
   +-------------+                            |   ^        |
        ^                              write  |   |        | evicted:
        | evicted (clean,                     v   |        | nothing to
        | zero or copy page:                      |        | save, copy
        | can be made again)    +----------------+|        | still in swap
        +-----------------------| present, dirty ||        | or source
                                +----------------+|        v
                                   |      ^ touch |  +-------------+
                       evicted:    |      | (read |  | not present |
                       written to  |      | back) +--| copy in swap|
                       swap        v      |          +-------------+
                                +-------------+            ^
                                | not present |------------+
                                | copy in swap|   (same state)
                                +-------------+
```

The clock hand:

```
          hand
           |
           v
   [f0 A=0] [f1 A=1] [f2 A=1] [f3 A=0] ...
     ^ victim if not pinned
     (A = accessed flag; a frame with A=1 gets A=0 and one more chance)
```

## 5.6 The fault handler, step by step

What happens for one line of C, `x = p[3];`, with `p` pointing into the
window:

```
  thread code                    hardware              fault handler
  -----------                    --------              -------------
  ldr r0, [r1, #12]  ---------> MPU: two regions
  (r1 = 0x60001000)              match -> fault
                                 stacks r0-r3, r12,
                                 lr, pc, xpsr  ------> save r4-r11, s0-s31
                                                       MMFAR = 0x6000100C
                                                       decode: LDR word,
                                                         dest r0, base r1
                                                       lock
                                                       page 0x1 present?
                                                         no -> page-in
                                                       read frame + 0x00C
                                                       unlock
                                                       stacked r0 = value
                                                       stacked pc += 2
                                 unstacks  <---------- return
  next instruction <----------
  (r0 = p[3])
```

1. Assembly entry (for both MemManage and HardFault): save `r4` to `r11` and,
   on a chip with an FPU, `s0` to `s31`, so the handler can read and write
   every register of the interrupted code.
2. Check that this is a data access to the window: `MMARVALID` and
   `DACCVIOL` set and `MMFAR` inside the window. For a HardFault, also check
   `HFSR.FORCED`. If not, pass the fault on to the normal handler.
3. Find the interrupted stack frame (main or process stack, basic or
   floating-point frame) from the `EXC_RETURN` value.
4. Read the instruction at the stacked PC and decode it.
5. Take the global lock with interrupts masked.
6. For each memory access the instruction makes: find the mapping, check the
   permission, find or bring in the page, and read or write the frame.
7. Release the lock.
8. Write the results into the saved registers (or the floating-point
   registers), apply base-register write-back, advance the PC past the
   instruction, and advance the `IT` block state if the instruction was
   inside one.
9. Clear the fault status bits and return. The interrupted code continues as
   if the access had been a normal one.

## 5.7 Which instructions are emulated

The decoder must handle every load and store a compiler can produce, because
any of them can meet a pointer into the window:

| Group | Instructions |
|---|---|
| 16-bit loads and stores | `LDR`, `STR`, `LDRB`, `STRB`, `LDRH`, `STRH` with immediate or register offset; `LDRSB`, `LDRSH`; `LDM`, `STM` |
| 32-bit loads and stores | the same with 12-bit offsets, 8-bit offsets with pre/post-index and write-back, shifted register offsets, and the unprivileged `LDRT`/`STRT` forms |
| Doubles and multiples | `LDRD`, `STRD` (all index modes), `LDM`/`STM` increment-after and decrement-before, with write-back |
| Exclusives and atomics | `LDREX`, `STREX` (word, byte, halfword), and the ARMv8-M acquire/release forms `LDA`, `STL`, `LDAEX`, `STLEX` and their byte and halfword variants |
| Floating point | `VLDR`, `VSTR` (single and double), `VLDM`, `VSTM` |
| Loads into PC | `LDR pc, [...]` and `LDM` with `pc` in the list (computed jumps through a table in the window) |
| Hints | `PLD`, `PLI` never fault, so they need no handling |

Anything else (for example `TBB`/`TBH` with a table in the window) is
reported as unsupported.

**Atomics.** `LDREX`/`STREX` cannot use the real exclusive monitor, because
the real access never happens. The emulator keeps its own reservation per
core: `LDREX` records the address; any emulated store by any core to that
address cancels it; `STREX` succeeds only if the reservation is still there.
Since every write to the window is emulated, nothing can slip past. C11 and
C++ atomics therefore work on data in the window, on both cores.

**Floating point.** If the interrupted code had an active floating-point
context, `s0` to `s15` are in its stack frame and are reloaded from there on
return; the handler updates those copies. `s16` to `s31` are live registers
and are updated directly.

**Unaligned accesses** are emulated byte by byte when they cross a page
boundary.

## 5.8 Access from the kernel side

The kernel, drivers and DMA must not use pointers into the window. They use:

- `smmu_read()` and `smmu_write()`: copy between a virtual range and normal
  memory, without faults (like `copy_from_user` in Linux);
- `smmu_pin()`: bring a page in, lock it in RAM, and get its physical
  address. Until `smmu_unpin()`, that address can be used at full speed, also
  by DMA. This is the "fast path" for bulk processing.

## 5.9 Faults the MMU cannot resolve

An access to an unmapped address, a write to a read-only mapping, an I/O
error or an unsupported instruction calls a hook. The default is to stop
with a report (address, PC, instruction, core). A program can instead choose
to skip the access (loads return zero, stores are dropped). This is useful
in tests and for watching memory.

# 6. SMP

## 6.1 One lock, no shootdown

On a real SMP system with MMUs, each core caches translations in its own
TLB. Changing a page table means telling every other core to drop its stale
entries: the "TLB shootdown", a source of many bugs.

The software MMU caches nothing. Every access, on every core, takes the
global lock, reads the current page table, and finishes before the lock is
released.

```
  Real SMP with MMUs                    Software MMU on 2 x Cortex-M33

  core 0         core 1                 core 0            core 1
  +------+       +------+               +---------+       +---------+
  | TLB  |       | TLB  |  stale        | fault   |       | fault   |
  | copy |       | copy |  copies!      | handler |       | handler |
  +--+---+       +--+---+               +----+----+       +----+----+
     |   change ->  |                        |                 |
     |   needs IPI  |                        +-----+     +-----+
     v   shootdown  v                              v     v
  +-------------------+                     +-----------------+
  |    page tables    |                     | ONE lock        |
  +-------------------+                     | page tables     |
                                            | frames          |
                                            +-----------------+
                                            nothing cached:
                                            no shootdown
```

Therefore:

- unmapping a page, changing permissions or evicting a page takes effect on
  both cores immediately;
- no inter-processor interrupt is needed;
- each emulated access is atomic and sequentially consistent with every
  other emulated access, on both cores. Atomic instructions work (section
  5.7).

The price is contention: two cores that both use the window heavily will
wait for each other. With accesses of 2 µs and page-ins of up to a few
hundred µs, this matters only under heavy use, and is another reason to keep
hot data out of the window.

## 6.2 Per-core setup

The MPU is per core. Each core must program the two trap regions and enable
the MemManage fault when it starts (`smmu_mpu_install()`).

## 6.3 The lock

- On the RP2350 the lock uses one of the 32 **SIO hardware spinlocks**
  (µOS++ uses spinlock 0 for its kernel lock; the MMU would use another).
- On QEMU AN521, an `LDREX`/`STREX` lock word, as the µOS++ Cortex-M33 port
  does.
- On the single-core STM32H5, masking interrupts is enough.

## 6.4 Lock order

```
   thread or ISR code
        |
        v
   kernel lock (µOS++)   <- may be held when a fault happens
        |
        v
   smmu lock             <- always the last one; the fault path
                            never takes any other lock
```

The MMU lock is always the **last** lock taken. The fault path never calls
the kernel and never takes the kernel lock. A fault can therefore happen
safely while the kernel lock is held: for example, the kernel copies a
message into a buffer that lives in the window, inside its own critical
section. The fault escalates to a HardFault (interrupts are masked), the
handler takes the MMU lock, completes the copy, and returns.

# 7. Working with µOS++ IIIe SMP

## 7.1 Threads stay privileged

The µOS++ kernel expects its threads to run privileged: its critical
sections use `cpsid`/`PRIMASK`, which unprivileged code cannot use.
Approaches that trap only unprivileged accesses would force a redesign of the
kernel. Because the trap window works for privileged code (section 2.2),
**µOS++ threads keep running exactly as today**, and they can use any kernel
API with data in the window.

## 7.2 Finding the current address space

The kernel keeps the thread running on each core in
`os::rtos::scheduler::current_thread_[cpu]`. The MMU port function
`smmu_port_current_space()` reads it in the fault handler and looks up the
address space bound to that thread (a small table, or the optional thread
user storage).

```
  fault on core 1
        |
        v
  cpu = port_cpu_id()                      -> 1
  th  = scheduler::current_thread_[1]      -> thread "decoder"
  sp  = space bound to th                  -> space "decoder"
        |
        +-- mapping found in "decoder"?  yes -> use it
        |                                no  -> try the global space
        v
  page table of that space
```

This means:

- **no change to the context switch** is needed for the software MMU;
- a thread that migrates from one core to the other keeps its address space
  automatically.

## 7.3 Fault handlers

The µOS++ start-up code defines `MemManage_Handler` and `HardFault_Handler`
as weak symbols, so the MMU can provide its own. Non-MMU faults are passed
on. The HardFault path must be passed on to the original handler, which also
serves semihosting `BKPT` calls when no debugger is attached.

## 7.4 What needs a port change

The native protection tier (MPU domains per thread, option D) must reprogram
a few MPU regions on every context switch, in `switch_stacks()` of the
Cortex-M33 and RP2350 ports. This is a small change in the
`micro-os-plus-iii-cortexm` port, and would go through the usual
submodule process.

## 7.5 Slow backends: the pager thread

When a page must come from a slow device (an SD card, a flash file system),
the fault handler cannot wait milliseconds with interrupts masked. Because
the fault is precise, the instruction can be **restarted**:

1. the handler queues a request for the page to a **pager thread**;
2. it changes the saved PC so that the faulting thread, on return, enters a
   small function that waits on a semaphore;
3. the pager thread reads the page, maps it, and releases the semaphore;
4. the waiting function returns to the original instruction, which runs
   again and now finds its page.

```
  thread T                 fault handler            pager thread
  --------                 -------------            ------------
  ldr r0,[r1] --fault-->   page on SD card:
                           queue request ---------> (wakes up)
                           saved pc = wait stub
              <--return--
  wait stub: sem.wait()                             read 4 KB from SD
  (T sleeps; other                                  (milliseconds,
   threads run)                                      interrupts on)
                                                    map the page
              <------------------------------------ sem.post()
  wait stub returns to
  the same ldr r0,[r1]
  --fault--> page present: emulated in ~2 us
  continues
```

Other threads keep running meanwhile. If the fault happened where waiting is
impossible (in an interrupt handler, or with the scheduler locked), the
handler falls back to a synchronous read, or stops with a report, depending
on configuration.

## 7.6 Building against the suite

The test programs can be built with the µOS++ test system without changing
the suite: CMake's `CMAKE_PROJECT_INCLUDE` hook, together with
`cmake_language(DEFER ...)`, can add the MMU test executables after the
platform and kernel targets exist, in a separate build folder. This still
has to be tried in practice.

# 8. Where pages are stored

## 8.1 Why flash must not be swap

"Swap" receives every dirty page that is evicted, so it is written often. The
flash on these chips is a poor place for that:

| Problem | SPI NOR flash (RP2350, 16 MB) | STM32H5 internal flash |
|---|---|---|
| Smallest erasable unit | 4 KB sector | 8 KB sector |
| Time to store one 4 KB page | erase about 45 ms typical (up to 400 ms), plus programming 16 x 256 B at about 0.4 to 0.7 ms each: about **50 to 60 ms** | milliseconds per sector |
| Endurance | about 100 000 cycles per sector | about 10 000 cycles (100 000 in the high-cycle area, up to 48 KB per bank) |
| Effect on the system | no code from flash and **no PSRAM** on either core while it runs (they share the QMI bus) | the bank being written cannot be read |

(The flash figures are typical for 16 MB QSPI NOR parts of the W25Q128 class.
Check the datasheet of the actual part.)

A rough wear estimate: 100 page-outs per second, spread perfectly over 8 MB
of flash (2048 sectors), erases every sector once every 20 seconds. 100 000
cycles are used up in about three weeks, and much sooner without perfect
wear levelling. Giving "half the flash" to swap does not help: the problem is
wear and stalls, not size. In addition, a stall of 50 ms or more cannot
happen inside the fault handler, which works with interrupts masked.

## 8.2 The right roles

```
           speed                                         size
             ^                                             |
             |   +-----------------------------------+     |
             |   | SRAM: page frames (64-128 KB)     |     |
             |   +-----------------------------------+     |
             |          | page-out     ^ page-in           |
             |          v              |                   |
             |   +-----------------------------------+     |
             |   | PSRAM 8 MB: SWAP                  |     |
             |   | no wear, ~130-150 us per 4 KB     |     |
             |   +-----------------------------------+     |
             |                         ^ page-in           |
             |                         | (read only)       |
             |   +-----------------------------------+     |
             |   | flash 16 MB: COPY SOURCES         |     |
             |   | assets, tables; never written     |     |
             |   | by paging                         |     |
             |   +-----------------------------------+     |
             |          ^ pager thread only (slow)         |
             |   +-----------------------------------+     |
             |   | SD card: memory-mapped files      |     v
             |   +-----------------------------------+
```

| Storage | Role | Why |
|---|---|---|
| **SRAM** | page frames | the only memory the emulated accesses really touch |
| **PSRAM** (8 MB on RP2350B boards) | **swap** | no wear, byte addressable, a 4 KB copy takes 130 to 150 µs (measured) |
| **Flash** (16 MB on RP2350 boards) | **read-only source** for copy mappings (assets, tables, images) | read-only use causes no wear and no stalls; written pages are copied to swap (copy-on-write) |
| **Flash partition** | optional, explicit "commit" with `smmu_sync()` | rare, done by the pager thread with the erase code in SRAM; off by default |
| **SD card** | persistent memory-mapped files (`SMMU_MAP_BACKEND`) or large cold swap (up to **1 GB** raw MBR partition) | built-in FTL wear levelling, replaceable, no XIP lockout; measured **2.1–2.3 ms** per 4 KB page (1.7–1.9 MB/s) over 25 MHz SPI1 on RP2350-PiZero (`tests/rp2350-pizero-sdswap/`). Bare-metal polling works today; preemptive RTOS use requires the pager thread (`SMMU_BE_SLOW`) |

## 8.3 What each backend must declare

So that the MMU can enforce these rules, each backend states what it is:

- **memory-mapped**: can be copied with `memcpy` (SRAM, PSRAM, OCTOSPI RAM);
- **writable**;
- **wear-limited**: refused as swap;
- **slow**: may only be used through the pager thread.

## 8.4 STM32H5 boards without PSRAM

On the WeAct H562 boards there is no PSRAM. The choices are:

- no swap at all: only clean pages (zero pages never written, copy pages from
  flash) can be evicted, and dirty anonymous pages stay in RAM. Still useful
  for copy-on-write of flash data and for protection;
- an SD card as swap through the pager thread (slow, but no flash wear);
- an OCTOSPI PSRAM added to a custom board, which makes the H5 equivalent to
  the RP2350B case, with a faster (octal) interface.

# 9. Performance

## 9.1 Measured on the Pi-Zero RP2350B

The benchmark in `bench/rp2350-pizero/` runs bare metal on one core, with the
whole program (and the fault handler) in SRAM, and times every operation
with the DWT cycle counter. Conditions: clk_sys **150 MHz** (1.10 V, official
spec, QMI `CLKDIV` 2 → PSRAM SCK ~75 MHz) and **250 MHz** (1.25 V,
experimental overclock, QMI `CLKDIV` 4 → PSRAM SCK ~62 MHz with
`MIN_DESELECT >= 50 ns`), PSRAM (APS6404 class, 8 MB, chip select on GPIO47),
trap window at `0x60000000` covered by MPU regions 6 and 7. Every figure is an
average over thousands of operations and includes a loop overhead of about
2 to 3 cycles (a subtract and a branch). Both runs checked that every emulated
read and write really reached the SRAM page, and that every PSRAM copy was
intact (`64/64` verified, `RESULT: PASS`).

**One access:**

| Operation | 150 MHz (`CLKDIV 2`) | 250 MHz (`CLKDIV 4`) |
|---|---|---|
| SRAM load or store | 4 cyc / 27 ns | 4 cyc / 16 ns |
| PSRAM load, XIP cache hit | 4 cyc / 27 ns | 4 cyc / 16 ns |
| PSRAM load, XIP cache miss | 75 cyc / 500 ns | 142 cyc / 568 ns |
| PSRAM load / store, uncached alias (`0x15000000`) | 57 / 43 cyc (380 / 287 ns) | 108 / 83 cyc (432 / 332 ns) |
| Window access, trap only (fault in, skip, return) | 50 cyc / 0.33 µs | 51 cyc / 0.20 µs |
| Window access, emulated (decode, spinlock, mapping and page table lookup, access, register write-back) | 228 to 247 cyc (**1.52 to 1.65 µs**) | 231 to 247 cyc (**0.92 to 0.99 µs**) |
| Window access, emulated, with `s0`-`s31` saved | 295 to 313 cyc (**1.97 to 2.09 µs**) | 297 to 313 cyc (**1.19 to 1.25 µs**) |
| The same, with `PRIMASK` set (arrives as a HardFault) | 299 cyc / 1.99 µs | 301 cyc / 1.20 µs |

The three window rows each cover three instruction forms (16-bit `LDR`,
16-bit `STR`, 32-bit `LDR.W`); the 32-bit form costs about 15 cycles more,
for reading the second half of the instruction.

**One page copy** (each copy to or from a different PSRAM address, so the
XIP cache is cold):

| Copy | 150 MHz: 1 KB / 4 KB (rate) | 250 MHz: 1 KB / 4 KB (rate) |
|---|---|---|
| PSRAM to SRAM, cached alias | 35.1 / 150.1 µs (27 to 29 MB/s) | 39.0 / 167.2 µs (24 to 26 MB/s) |
| PSRAM to SRAM, uncached alias | 37.0 / 147.9 µs (28 MB/s) | 39.5 / 158.0 µs (26 MB/s) |
| SRAM to PSRAM, uncached alias | 32.4 / 129.5 µs (32 MB/s) | 36.7 / 146.9 µs (28 MB/s) |
| SRAM to PSRAM, cached alias | 105.6 / 422.2 µs (10 MB/s) | 120.8 / 483.2 µs (8.4 MB/s) |
| SRAM to SRAM (reference) | 4.7 / 18.8 µs (217 MB/s) | 3.1 / 12.3 µs (332 MB/s) |

What the measurements show:

- **The cost of the trap itself is small** (about 46 cycles beyond the
  loop). Most of the time is the software: decoding, locking and looking up
  take about 180 cycles, and saving the floating-point registers about 65.
  This is where optimisation helps (sections 9.5 and 9.6).
- **The HardFault path costs nothing extra.** Accesses from inside
  `PRIMASK` critical sections, as in µOS++, are as fast as the others.
- **Page-out must use the uncached alias.** Writing a page through the cached
  address is three times slower, because each cache line is first read from
  PSRAM (write-allocate) and written back later.
- **Reading through the cache or around it costs the same** for a cold page,
  so page-in can use either; the uncached alias avoids evicting useful lines
  from the 16 KB XIP cache.
- **Overclocking speeds up emulation, not PSRAM.** At 250 MHz, the APS6404
  PSRAM cannot run at `CLKDIV=2` (125 MHz exceeds its reliable window);
  stepping `CLKDIV` to 4 (62.5 MHz SCK) keeps PSRAM reliable while cutting
  emulated access latency by 1.66×, at the cost of ~10% slower page copies
  and ~2.15× core dynamic power.

## 9.2 Where the time goes

The original estimate, step by step, next to the measurement:

| Part of the handler | Estimated cycles | Measured cycles |
|------------------------------------------|------------------|------------------|
| Exception entry and return, skipping the instruction | about 25 | about 46 |
| Save `r4`-`r11`, read fault registers, decode, lock, find the mapping and page, access, write the registers back | about 120 to 170 | about 180 to 200 |
| Save and restore `s0`-`s31` | about 70 to 90 | about 65 |
| **Total** | **about 250 to 400** | **about 295 to 313** |

The benchmark handler is simpler than the full design: it decodes only word
loads and stores and has a single address space. The full decoder adds a few
branches for each access, and a lookup in the current thread's space adds a
few dozen cycles under µOS++. **A realistic figure for the complete design is
2 to 2.5 µs per access at 150 MHz.**

| | RP2350 at 150 MHz (measured) | STM32H5 at 250 MHz (estimated) |
|---|---|---|
| Emulated access, page resident | **2.0 to 2.1 µs** | about 1.2 to 1.5 µs |
| Native SRAM load | 27 ns per loop step, 1 to 2 cycles for the load | about 4 to 8 ns |
| PSRAM through XIP: cache hit / miss | 27 ns / 500 ns | (no PSRAM fitted) |

The handler must run from SRAM on the RP2350: from flash, through the XIP
cache, it would be much slower.

Time for one 32-bit read on the RP2350B at 150 MHz (measured; logarithmic
feel, not to scale):

```
  SRAM                    |  27 ns (loop step)
  PSRAM, cache hit        |  27 ns
  PSRAM, uncached         |===  380 ns
  PSRAM, cache miss       |====  500 ns
  software MMU, resident  |==============  2.0 us
  software MMU, page-in   |================================... 150 us
  from PSRAM (4 KB)       |    (+130 us if a dirty page is written back)
  flash write (if it were |==========================================...
  used as swap)           |  ~50 000 us (datasheet, not measured)
```

## 9.3 Bringing a page in from PSRAM

Measured (section 9.1): reading about 27 MB/s, writing about 32 MB/s through
the uncached alias.

| Page size | Page-in | Page-in plus writing back a dirty victim |
|---|---|---|
| 4 KB | 150 µs | about 280 µs |
| 1 KB | 35 µs | about 67 µs |

The page-in time is about **75 emulated accesses**. A page that is touched
more than a few hundred times while it is resident is cheap to bring in;
the emulation of the accesses costs more than the copy.

## 9.4 Interrupt latency

In the simple design the copy is done with interrupts masked, so a page-in
blocks interrupts for 150 µs (4 KB), or about 280 µs when a dirty page is
written back first; with 1 KB pages, 35 to 67 µs. The emulation of a single
access masks them for only about 1 µs. Hundreds of microseconds are too
long for USB, audio, or fast serial links. The fix is to hold the lock only
while changing the tables: mark the frame "in transit", copy with interrupts
enabled (or with DMA), then take the lock again to finish. An access by
another core to the same page waits for the transit to end.

## 9.5 What the numbers mean

- For data used in tight loops, transparent access through the window is
  **about 75 times slower than an SRAM loop** (and more than 100 times
  slower than a single SRAM load), and about four times slower than reading
  PSRAM directly even on a cache miss. On an RP2350B, simply mapping
  the PSRAM through an MPU region is faster and simpler for such data.
- Pinning changes the picture: **one fault per page instead of one per
  access**:

  ```
    summing 1024 words of one 4 KB page

    transparent:  1024 x 2.0 us                   = ~2.1 ms
    pinned:       1 pin (0.15 ms if paged in)
                  + 1024 native loads (~27 us)    = ~0.18 ms, or ~30 us
                                                    if already resident
  ```

- Pinning is not automatic: the code calls `smmu_pin()` and works through
  the returned pointer. It is a deliberate choice, made for the hot paths.
- The software MMU pays off when the data is cold or sparse, or when the
  *features* (separate address spaces, copy-on-write, overcommit, guard
  pages, watching accesses) are the point.
- **Optimisations implemented and measured:** saving `s0`-`s31` only for
  floating-point instructions (`0xEC00`/`0xED00` first halfword), keeping a
  one-entry per-core translation cache cleared under the lock (no shootdown),
  an inline fast path (`fast_l`) for common single-register loads and stores,
  relocating the vector table (`VTOR`) into SRAM, and testing at 250 MHz.
  Together these cut the full library's emulated `LDR` from **613 cycles
  (4.09 µs)** down to **357 cycles (2.39 µs)** at 150 MHz and **1.44 µs** at
  250 MHz (section 9.6).

## 9.6 Full library measurements (`tests/rp2350-pizero/`)

The complete library (`smmu/`) was tested on the Pi-Zero RP2350B with an 8 MB
virtual window (`0x60000000`), 192 KB of SRAM page frames, 8 MB PSRAM swap
(uncached alias `0x15000000`), a 964 KB copy-on-write flash asset pack read
through the uncached flash alias (`0x1400b000`) with `SMMU_BE_VERIFY`, and
the vector table relocated to SRAM. All four builds passed **212/212 checks**
with **0 flash verify retries**, and confirmed that `STREX` to the trap window
traps on RP2350B silicon (so emulated exclusives work). The same suite also
passed **202/202 checks** on QEMU `mps2-an505` for both 4 KB and 1 KB pages.

| Metric | 4 KB @ 150 MHz | 1 KB @ 150 MHz | 4 KB @ 250 MHz | 1 KB @ 250 MHz |
|---|---:|---:|---:|---:|
| PSRAM QMI `CLKDIV` / SCK | `2` (~75 MHz) | `2` (~75 MHz) | `4` (~62 MHz) | `4` (~62 MHz) |
| Frames in 192 KB SRAM / `.bss` | 48 / 291 KB | 192 / 342 KB | 48 / 291 KB | 192 / 342 KB |
| Emulated `LDR` (fast path) | 357 cyc / 2.39 µs | 357 cyc / 2.39 µs | 358 cyc / 1.44 µs | 358 cyc / 1.44 µs |
| Emulated `STR` (fast path) | 389 cyc / 2.60 µs | 389 cyc / 2.60 µs | 388 cyc / 1.56 µs | 388 cyc / 1.56 µs |
| Emulated `LDR`, `PRIMASK` (HardFault) | 371 cyc / 2.48 µs | 371 cyc / 2.48 µs | 372 cyc / 1.49 µs | 372 cyc / 1.49 µs |
| Emulated `LDRD` (general path) | 855 cyc / 5.71 µs | 853 cyc / 5.69 µs | 854 cyc / 3.42 µs | 856 cyc / 3.43 µs |
| Emulated `VLDR` (FP registers saved) | 758 cyc / 5.06 µs | 757 cyc / 5.05 µs | 757 cyc / 3.03 µs | 758 cyc / 3.04 µs |
| Scenario 2: flash CoW `noise.bin` CRC (512 KB, emulated) | 481 ms (3.67 µs/w) | 483 ms (3.68 µs/w) | 309 ms (2.36 µs/w) | 310 ms (2.36 µs/w) |
| Scenario 2: `noise.bin` via `smmu_pin` (Tier B) | 154 ms (1.18 µs/w) | 156 ms (1.19 µs/w) | 113 ms (0.87 µs/w) | 114 ms (0.87 µs/w) |
| Scenario 3: 1 MB array fill, emulated | 1372 ms (5.24 µs/w) | 1374 ms (5.24 µs/w) | 838 ms (3.20 µs/w) | 840 ms (3.20 µs/w) |
| Scenario 3: 1 MB array seq check, emulated | 691 ms (2.64 µs/w) | 695 ms (2.65 µs/w) | 437 ms (1.67 µs/w) | 439 ms (1.67 µs/w) |
| Scenario 3: 1 MB array random check (4k ops) | 520 ms (130.1 µs/w) | 148 ms (37.1 µs/w) | 536 ms (134.1 µs/w) | **144 ms (36.1 µs/w)** |
| Scenario 3: 1 MB array fill / check, pinned | 97 / 77 ms (372 / 296 ns/w) | 100 / 80 ms (384 / 307 ns/w) | **90 / 67 ms** (344 / 257 ns/w) | 92 / 69 ms (351 / 264 ns/w) |
| Scenario 3: 1 MB hash table insert (32k nodes) | 2377 ms (73.7 µs) | 2379 ms (73.8 µs) | **1441 ms (44.7 µs)** | 1443 ms (44.7 µs) |
| Scenario 3: 1 MB hash table random lookup (3k ops) | 1951 ms (650 µs) | 605 ms (202 µs) | 1990 ms (663 µs) | **571 ms (190 µs)** |

What the full-library matrix shows:

- **1 KB vs 4 KB pages:** for sequential streaming, pinned bulk access, and
  tight SRAM budgets, **4 KB** is slightly faster and uses 4× less page-table
  RAM (16 KB vs 64 KB for an 8 MB space). For random, sparse, or
  pointer-chasing structures larger than SRAM (random array checks and hash
  lookups), **1 KB pages are 3.2× to 3.5× faster**, because each swap transfer
  is 4× smaller and the same 192 KB frame pool holds 192 distinct pages
  instead of 48.
- **Tier B pinning dominates clock speed:** at the official **150 MHz** clock,
  a pinned sequential check (`296 ns/word`) is **5.6× faster** than an
  emulated sequential check even at **250 MHz** (`1.67 µs/word`).
- **150 MHz vs 250 MHz:** **150 MHz @ 1.10 V** remains the recommended default
  for production firmware (within the RP2350 specification, ~2.15× lower core
  dynamic power, and optimal 75 MHz PSRAM `CLKDIV=2`). **250 MHz @ 1.25 V** is
  an experimental overclock that cuts CPU-bound emulated latencies by ~1.65×
  (with **1 KB + 250 MHz** giving the fastest absolute benchmark results across
  both sequential and random workloads), while pure PSRAM swap misses are
  marginally slower due to `CLKDIV=4`.

## 9.7 Building 150 MHz / 250 MHz & Custom Configurations

Every RP2350 `tests/` build directory (`tests/rp2350-pizero`,
`tests/rp2350-pizero-app`, `tests/rp2350-pico2-app`,
`tests/rp2350-pizero-sdswap`, `tests/rp2350-pizero-sdmat`,
`tests/rp2350-pizero-smp-sdmat`, plus `tlb_smmu/` and its test suites) accepts
`make` overrides before building, placing each configuration into its own
`build-*` subfolder (`bench/rp2350-pizero` uses a single `build/` folder):

| Variable | Applies To | Default | Options & Notes |
| --- | --- | :---: | --- |
| `SYS_KHZ` | all RP2350 suites | `150000` (`250000` in `sdmat`, `smp-sdmat`, `tlb_smmu`) | `150000` (1.10 V official), `250000` (1.25 V overclock), `200000` (1.20 V), `120000`, `100000`, `48000` (1.10 V). Auto-scales VREG, Flash QMI M0, PSRAM QMI M1, UART0 `115200`, and SPI1 baud. |
| `PAGE_SHIFT` | `qemu-an505`, `pizero`, `pizero-app`, `pico2-app` | `12` | `12` (4 KB pages) or `10` (1 KB pages); SD suites and `tlb_smmu/` stay at `12` to align with 8 × 512 B SD blocks. |
| `FRAMES_KB` | all RP2350 `tests/` suites | `128`–`224` | Physical SRAM page-frame pool size in KB (`192`/`160` on Pi-Zero, `224`/`176` on Pico 2, `128`/`208` on `smp-sdmat`, `128` on `tlb_smmu`). |
| `BIGDATA_KB` | `tests/rp2350-pizero` | `1024` | Working-set size in KB for Scenario 3 (`array` + `hash table`). |
| `SD_SPI_MHZ` | `sdswap`, `sdmat`, `smp-sdmat`, `tlb_smmu` | `25` | microSD SPI1 clock in MHz (e.g., `25`, `15`, `12`). |
| `MAT_N` / `MAT_B` | `sdmat`, `smp-sdmat` | `1500` / `50` | Blocked matrix size `N` and block size `B` (`N % B == 0`). |
| `MAT_FLOAT` | `smp-sdmat` | `0` | `0` = 64-bit `double` (soft-FP); `1` = 32-bit `float` (hardware `FPv5-SP-D16` `vfms.f32`). |
| `INTERACTIVE` / `RV_TOOLCHAIN` | `tlb_smmu/tests/rp2350-unix-lite` | `0` / xPack RV32 GCC | `INTERACTIVE=1` builds the live UART0 shell; `RV_TOOLCHAIN` builds Hazard3 `rv_sup` + `*-RV.BIN` apps. |
| `EXTRA_DEFS` | RP2350 `tests/` & `tlb_smmu/` suites | *(empty)* | Extra `-D` macros (e.g., `-DPICO2_UART_TX_PIN=...`, `-DPICO2_LED_PIN=...`; not used in `qemu-an505`). |
| `CROSS` / `UOS_ROOT` / `UOS_TESTS` / `UOS_BUILD` | all RP2350 suites | `arm-none-eabi-` | Toolchain prefix and µOS++ board-support paths (`UOS_ROOT` used by `smp-sdmat` and `tlb_smmu/`). |
| `TIMEOUT` / `OPENOCD` | all `run.sh` scripts | `600` (`90` in `bench`, `120` in `unix-lite`, `1800` in `sdmat`/`smp-sdmat`) | Environment overrides for `./run.sh`. |

```sh
# Example: build & run 150 MHz (official) and 250 MHz (overclock) side-by-side
cd tests/rp2350-pizero
make PAGE_SHIFT=12 SYS_KHZ=150000 && ./run.sh build-p12-150000/smmu-test.elf
make PAGE_SHIFT=12 SYS_KHZ=250000 && ./run.sh build-p12-250000/smmu-test.elf
make PAGE_SHIFT=10 SYS_KHZ=250000 && ./run.sh build-p10-250000/smmu-test.elf
```

# 10. The hybrid model

## 10.1 Three tiers

| Tier | Mechanism | Cost per access | What goes there |
|---|---|---|---|
| **A: native, protected** | per-thread MPU regions over SRAM or PSRAM, changed at each context switch | native (SRAM a few ns, PSRAM about 10 ns on a cache hit) | hot data, stacks, buffers in tight loops, DMA buffers |
| **B: paged, pinned** | a software MMU page held with `smmu_pin()` while it is processed | one fault per page, then native | bulk processing of large data, one page at a time |
| **C: paged, transparent** | software MMU, every access emulated | about 2 µs | cold, sparse or rarely touched data; debugging |

How one application spreads its data over the tiers:

```
                      +--------------------------------------+
   hot loop, DMA,     | TIER A  native, MPU-protected        |
   stacks, ISR data ->| SRAM / PSRAM, per-thread regions     |  ~ns
                      +--------------------------------------+
                      +--------------------------------------+
   bulk work on       | TIER B  paged, pinned                |
   big data, page  -->| smmu_pin(page) -> native pointer     |  1 fault
   by page            | -> process -> smmu_unpin()           |  per page
                      +--------------------------------------+
                      +--------------------------------------+
   cold, sparse,      | TIER C  paged, transparent           |
   copy-on-write,  -->| plain C pointers into the window,    |  ~2 us
   watched data       | every access emulated                |  per access
                      +--------------------------------------+
```

The decision for each piece of data:

```
   touched in a tight loop, by DMA, or by a fast ISR?
       yes -> TIER A
       no  -> processed in bulk, one region at a time?
                yes -> TIER B (pin, process, unpin)
                no  -> needs copy-on-write, overcommit, a private
                       address space, or access watching?
                         yes -> TIER C
                         no  -> TIER A (simplest)
```

## 10.2 Usage scenarios

**1. Thread isolation and stack overflow detection (tier A).**
Each µOS++ thread may only touch its own stack and data and the areas it
shares on purpose. A wrong write gives a fault that names the thread and the
address, instead of silent corruption. Guard regions below the stacks catch
overflows at once. With the SMP scheduler, a thread that moves to the other
core keeps its protection, because each core loads the regions when it
switches threads. The cost is a few dozen cycles per context switch.

```
   thread T1 stack                 at each context switch to T1:
  +------------------+ top          MPU region 0 = T1 stack  (r/w)
  |                  |              MPU region 4 = T1 guard  (r/o)
  |   used stack     |
  |        |         |              a push below the stack bottom
  |        v         |              hits the guard -> MemManage:
  +------------------+ bottom       "T1 stack overflow at pc ..."
  |  guard, 32+ B    |              instead of silently overwriting
  +------------------+              the data of the next thread
```

**2. Large assets in the 16 MB flash, used as if they were in RAM (tiers B
and C).**
Fonts, images, sound samples, maps, lookup tables, a small database. They are
mapped as copy pages from flash. Only the touched pages are loaded. A thread
can patch its own copy (calibration, translations) without ever writing
flash. Clean pages are dropped when memory is short. A display driver pins
one tile or glyph page at a time; occasional lookups go through tier C.

```
  flash 0x10200000: font, 1 MB          window 0x60100000 (copy mapping)
  +--------------------------+          +--------------------------+
  | glyphs A-Z  (page 0)     |--copy--->| page 0: in a frame       |
  | glyphs a-z  (page 1)     |          | page 1: not loaded       |
  | CJK block   (page 2..)   |          | page 2..: not loaded     |
  +--------------------------+          +--------------------------+
  never written                          the thread patches page 0:
                                         it becomes dirty and goes
                                         to PSRAM swap if evicted
```

**3. Data structures larger than SRAM (tiers C and B).**
A big hash table or index, a sparse matrix, a graph, a cache of decoded
records, where only a small part is hot at any time. The window can be much
larger than the 520 KB of SRAM, backed by the 8 MB PSRAM. Unlike direct
PSRAM use, the structure lives in a private address space, and pages never
touched use no PSRAM at all.

**4. Sparse and over-committed address spaces (tier C).**
Each thread reserves a large range (for example 1 MB) for a growing buffer,
log or arena, and touches only part of it. Memory is used only for pages
actually written. Useful when many threads have unpredictable peak needs:
reserve generously, pay only for real use.

**5. Copy-on-write snapshots and configuration (tier C).**
A configuration or state block is mapped copy-on-write from a flash image.
The application changes it freely. "Factory reset" is unmap and map again.
"Commit" is an explicit, rare `smmu_sync()` to a dedicated flash partition,
done by the pager thread.

**6. Memory-mapped files (tier B, with the pager thread).**
A file on an SD card or in a flash file system appears as a range of
addresses; pages are loaded when touched.

**7. Debugging and instrumentation (tier C, temporarily).**
A suspect variable or buffer is moved into the window. Every access to it
now goes through the handler, which can log who touched it (PC, core,
thread), check invariants on each write, or stop at the first wrong write.
It works like an unlimited number of data watchpoints, beyond the four
hardware comparators of the DWT. Slow, but only for that data, and only
while debugging.

```
  struct state *s = (struct state *)0x60300000;   // watched copy
  ...
  s->count = 7;      --fault--> handler logs:
                                "write 4 B at 0x60300010 = 7,
                                 pc 0x10004a2c, core 1, thread net"
                                checks the invariant, completes the write
```

**8. Safe sharing between cores and threads (tiers A and C).**
Shared data that is rarely written (status tables, statistics, descriptors)
lives in the global space. Every access is serialised, so it is consistent
on both cores, and permissions change instantly on both: for example, a
table can be made read-only after start-up, and a stray write from either
core is caught.

## 10.3 Where it does not fit

- **Interpreter heaps (MicroPython, Lua) and general `malloc` in tier C.**
  They touch memory constantly. Put them in tier A, in PSRAM.
- **DMA buffers.** DMA bypasses both the MPU and the emulator. Use tier A,
  or a pinned tier B page whose physical address is given to the DMA.
- **Data used by fast interrupt handlers.** Keep it in tier A.
- **Stacks.** The processor writes the exception frame to the stack; a stack
  in the window would cause a stacking fault that cannot be emulated.
- **Code.** Instructions cannot be fetched from the window.

## 10.4 Example memory layouts

RP2350B with 8 MB PSRAM and 16 MB flash:

| Memory | Use |
|---|---|
| SRAM, 520 KB | kernel, stacks, hot data, 64 to 128 KB of page frames, the fault handler code |
| PSRAM, 8 MB | part tier A (thread heaps mapped directly), part swap for tiers B and C |
| Flash, 16 MB | code, and read-only asset images used as copy sources |

STM32H562 (640 KB SRAM, 2 MB flash, no PSRAM):

| Memory | Use |
|---|---|
| SRAM, 640 KB | kernel, stacks, hot data, 64 to 128 KB of page frames |
| Flash, 2 MB | code, and read-only images used as copy sources |
| SD card (optional) | memory-mapped files, or swap through the pager thread |

# 11. Limitations and risks

- **Speed** (section 9): transparent access is only for cold data.
- **No code and no stacks in the window** (section 10.3).
- **DMA and debuggers do not see the window.** A debugger reading
  `0x60000000` sees nothing. A GDB helper that reads through `smmu_read()`
  would be needed to inspect virtual memory.
- **Instruction coverage.** An instruction the decoder does not know stops
  the program with a report. The list in section 5.7 covers what GCC
  generates for ordinary C and C++, but hand-written assembly may need more.
- **TrustZone.** The design assumes the fault is taken in the same security
  state as the code that caused it. Calls between the Secure and Non-secure
  worlds with data in the window are not supported.
- **Interrupt latency during page-ins** until the "in transit" scheme of
  section 9.4 is done.
- **Lock contention** when both cores use the window heavily.
- **QEMU** confirms correctness, not speed. Timings come from the hardware
  benchmark (section 9.1); the STM32H5 figures are still estimates.

# 12. Plan

1. **Benchmark first, on real hardware. Done** on the Pi-Zero RP2350B
   (14 December 2026, `bench/rp2350-pizero/`): a minimal trap window, a
   handler that emulates word `LDR`/`STR`, and the DWT cycle counter,
   measured at both **150 MHz** and **250 MHz** (section 9.1). The results
   match the estimates at their lower end, so the design stands.
2. **Core library, bare metal, single core. Done** (`smmu/`,
   `tests/qemu-an505/`, `tests/rp2350-pizero/`): window, pages (1 KB and
   4 KB), spaces, mappings, clock replacement, memory/flash/PSRAM backends,
   full instruction decoder with inline fast path and one-entry per-core
   translation cache, conditional FP register save, `IT` blocks, exclusives,
   segmentation hook, 32-bit swap slots up to **1 GB** (`262,144 × 4 KB`), plus
   scenarios 2 (964 KB CoW flash assets) and 3 (1 MB array + 32k-node hash
   table swapped to PSRAM). Verified on QEMU AN505 (202/202 checks) and
   Pi-Zero RP2350B hardware at 150 MHz and 250 MHz (212/212 checks, section
   9.6).
3. **Real-application & SD-card swap suites on RP2350 hardware. Done**
   (14 December 2026):
   - `tests/rp2350-pizero-app/` (`docs/RP2350-PIZERO-APP.md`): 4 MB RGB565
     compositor/filter, 12.5 MB overcommitted multi-tenant telemetry DB (> 8 MB
     PSRAM), 48 kHz 4-voice synth & software watchpoints (**92/92 PASS** across
     4 configs).
   - `tests/rp2350-pico2-app/` (`docs/PICO2-STANDARD-APP.md`): no-PSRAM
     (`swap = NULL`) suite on stock 4 MB Pico 2 proving 1 MB Flash atlas
     demand paging + no-swap CoW dirty retention, 12.1 MB overcommit in
     80–180 KB SRAM, and 48 kHz synth (**84/84 PASS** across 4 configs).
   - `tests/rp2350-pizero-sdswap/` & `tests/rp2350-pizero-sdmat/`
     (`docs/RP2350-PIZERO-SDSWAP.md`): bare-metal SPI1 (25 MHz) microSD backend
     with MBR `0x82` auto-discovery up to **1 GB swap** + persistent
     `SMMU_MAP_BACKEND` + `smmu_sync()` + GP5 activity LED (**168/168 PASS**,
     1.7–1.9 MB/s, 0 errors at 150 and 250 MHz), plus an out-of-core **blocked
     1500 × 1500 `double` linear solver** (`17.58 MiB` matrix, 414.7 MiB SD
     I/O, 0 errors, `rel residual = 4.035e-15`, **PASS** in 17m 22s @ 250 MHz).
4. **Dual-core µOS++ IIIe SMP + `smmu` on RP2350 hardware. Done**
   (14 December 2026, `tests/rp2350-pizero-smp-sdmat/`, `docs/RP2350-PIZERO-SDSWAP.md`
   section 5.3): real 2-core µOS++ IIIe SMP threads (`OS_NCPU=2`,
   `OS_USE_SMP_SCHEDULER=1`), per-core MPU trap setup, SIO spinlock `31`
   (`smmu`) layered below kernel spinlock `0`, `MemManage`/`HardFault` handler
   chaining, dual-core Tier C coherence verification, and out-of-core
   `1500 × 1500` blocked solver in both `double` (soft-FP, `586.9 s`, `1.78×`
   speedup, `rel residual = 4.035e-15`) and hardware-FPU `float` (`vfms.f32`,
   `151.6 s`, `6.87×` speedup, `rel residual = 1.976e-06`), both **PASS** with
   `0` SD errors.
5. **Standalone Linux-style library with 2-level page tables & 32-entry ASID
   Software TLB (`tlb_smmu/` → `libtlb_smmu.a`). Done** (14–15 December 2026,
   `docs/TLB-SMMU.md`): 256 MB virtual window per process/thread (255 MB private
   + 1 MB POSIX named SHM IPC @ `0x6FF00000`) via lazy demand-allocated 2-level
   L1/L2 page tables (PSRAM L2 pool = 0 B SRAM L2 overhead), 16×2=32-entry
   per-core ASID-tagged Software TLB (`2.13×` faster than 1-entry cache on
   16-page strides, 99.9% hit rate), zero-IPI cross-core `tlb_mprotect()` TLB
   shootdown, POSIX `tlb_mmap` / `tlb_munmap` / `tlb_mprotect` / `tlb_msync` /
   `tlb_madvise` / `tlb_vmalloc` / `tlb_shm_open`, linker `.vram_bss`/`.vram_data`
   + `malloc`/`new` VRAM heap routing, and one-call µOS++ IIIe SMP
   `tlb_uos_bind_thread()` (**42/42 PASS** at 150 MHz and 250 MHz on Pi-Zero).
6. **RP2350-UnixLite OS & Auto-Switching Heterogeneous ARM + Hazard3 RISC-V
   (`tlb_smmu/tests/rp2350-unix-lite/`, branch `hetero`). Done** (15 December
   2026, `docs/TLB-SMMU.md` §8): real FAT32 Partition 1 + 1 GB microSD swap
   Partition 2, 4-slot unpinned SMP PIC loader (`UPIC` ARM + `URV3` Hazard3
   RV32IMAC), non-blocking shell with `kill`, `arch`, `shm`, and `rx`/`tx`
   CRC32 file transfer, dynamic on-demand per-app PTY mux (`mux.py`) with
   bidirectional keyboard input, and zero-reboot Core 1 hot-switching between
   2× ARM Cortex-M33 SMP (`ARCHSEL=0x0`) and ARM Core 0 + Hazard3 RISC-V Core 1
   (`ARCHSEL=0x2`) sharing `libtlb_smmu.a` and `0x6FF00000` POSIX SHM (**63/63
   PASS** on Pi-Zero @ 250 MHz). Branch `hetero-mixt` (`docs/TLB-SMMU.md`
   §8.7): the same `main.cpp` also builds as a **RISC-V root** (2× Hazard3
   µOS++ SMP, ARM apps on Core 1 switched to Cortex-M33), chosen with
   `./shell.sh --root arm|riscv`. No thread is pinned on either root: Core 1
   leaves scheduling with the µOS++ `cpu_online()` hot-plug call, and woken
   threads go to an idle core (wake placement), plus `vread`/`vwrite` bulk VRAM
   copies and two 1000×1000 float solvers (`MAT-ARM.BIN` + `MAT-RV.BIN`).
   **71/71 PASS on both roots.**
7. **SMP stress suite on QEMU AN521**: both cores hammering shared virtual data
   with atomics and eviction under pressure in CI.
8. **Pager thread** for slow backends (`SMMU_BE_SLOW`), and the "in transit"
   scheme for interrupt latency.
9. **Tier A**: MPU domains per thread, with the port change in
   `switch_stacks()`.
10. **STM32H5 board port** (WeAct H562, Nucleo H533).

Decisions still open:

- STM32H5 virtual trap window base address and OCTOSPI/FMC swap backend layout
  (all RP2350 page sizes, window addresses, and usage scenarios are finalized
  and hardware-verified).

# 13. References & Companion Documentation

- Arm, *ARMv8-M Architecture Reference Manual*, DDI0553B: rule `RLLLP` (MPU
  multiple matches), MPU registers, fault status registers.
- ST, RM0481, *STM32H523/533, H562/563/573 reference manual*: section 3.7.2
  (MPU regions), section 8.4.7 (ICACHE address remapping), flash high-cycle
  data area.
- ST, PM0264, *STM32 Cortex-M33 programming manual*.
- Raspberry Pi, *RP2350 datasheet*, and the Pico SDK register headers
  (`hardware/regs/qmi.h`: `ATRANS0..7`; `addressmap.h`; `m33.h`: `MPU_TYPE`).
- µOS++ IIIe SMP repository (`UOS_ROOT`, e.g. `micro-os-plus-iii`): the
  Cortex-M33 and RP2350 ports (`os-core-m33.cpp`, `os-core-rp2350.cpp`), and
  the start-up fault handlers (`exception-handlers.c`).
- Companion documents in `docs/`:
  - `docs/PICO2-STANDARD-APP.md` — standard Pico 2 (RP2350A, no PSRAM) real-application suite.
  - `docs/RP2350-PIZERO-APP.md` — Pi-Zero RP2350B (8 MB PSRAM swap) real-application suite.
  - `docs/RP2350-PIZERO-SDSWAP.md` — 1 GB microSD SPI1 swap, persistent `mmap`, and 1500×1500 single-core & dual-core SMP blocked matrix solvers.
  - `docs/TLB-SMMU.md` — `libtlb_smmu.a` (256 MB 2-level page tables + ASID Soft-TLB + POSIX SHM), `RP2350-UnixLite`, dynamic PTY mux, and heterogeneous ARM Cortex-M33 + Hazard3 RISC-V mode.
