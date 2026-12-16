---
title: "RP2350 Software MMU, Soft-TLB & Dual-Root Heterogeneous Unix-Lite OS"
subtitle: "Plain-English Technical Abstract: Virtual Memory, POSIX Shell, Multiplexed Terminals, OpenOCD Workflow, and Userland App Development"
date: "16 December 2026"
---

*This copy belongs to `micro-os-tlb-smmu-elf`: paths are relative to that folder, and the OS is built with CMake on µOS++ IIIe SMP, fetched by `scripts/clone-deps.sh` (Section 5.3).*

# 1. Executive Summary

This project turns a **Raspberry Pi RP2350B microcontroller** (Waveshare
RP2350-PiZero: 520 KB SRAM, 16 MB QSPI Flash, 8 MB QSPI PSRAM, microSD slot,
**no hardware MMU**) running at **250 MHz** into a Linux-style virtual-memory
operating system (**RP2350-UnixMixt**) that boots from a **single C++ codebase**
as either **2× Arm Cortex-M33 SMP** or **2× Hazard3 RISC-V SMP**, while
transparently running apps compiled for the **other** architecture by
hot-switching Core 1 on the fly without rebooting.

Every process — whether Arm or RISC-V — sees a **255 MB private virtual
address space** (`0x60000000`–`0x6FEFFFFF`), **1 MB of global POSIX shared
memory** (`0x6FF00000`–`0x6FFFFFFF`), a **FAT32 filesystem**, and its own
**interactive terminal window** over a single 115200-baud UART wire.

| Capability | Design | Hardware-Verified Result (250 MHz) |
|---|---|---|
| Virtual address window | 256 MB (`0x60000000`–`0x6FFFFFFF`), 4 KB pages | 255 MB private / ASID + 1 MB global SHM |
| Page tables & Soft-TLB | 2-level demand `L1 → L2` (PSRAM) + per-core 32-entry 2-way ASID TLB | `~2.12 µs` TLB hit (`2.13×` vs 1-entry cache), `0 B` SRAM for L2 |
| 3-tier memory backing | 128 KB SRAM cache + **7 MB PSRAM DMA (125 MHz)** + **1 GB microSD** | PSRAM **56.3 / 44.9 MB/s** (ARM), **54.1 / 43.5 MB/s** (RV32); SD **3.44 MB/s** SPI1 (default) / **4.93 MB/s** opt-in PIO 4-bit SDIO |
| Dual-root SMP + cross-ISA | Unpinned µOS++ IIIe SMP; live `ARCHSEL` Core 1 switch | **71/71 self-test PASS** in **~6 s** on both ARM and RISC-V roots (`0` err, `32/32` frames free) |
| Real 1000×1000 float solvers | `MAT-ARM.BIN` (6.4 MB, hw FPU) & `MAT-RV.BIN` (4.0 MB, soft-float) | **23.6 s** (`MAT-ARM`) & **13.4 s** (`MAT-RV`), `max\|x-x_true\| < 5e-6 PASS`, `0` SD wear |

# 2. Virtual Memory: Software MMU (`libtlb_smmu`) & Soft-TLB Techniques

## 2.1 Hardware Trap Tripwire (No Hardware MMU Required)

The RP2350 has no hardware MMU, so `libtlb_smmu` turns hardware memory
protection into an invisible trap window covering `0x60000000`–`0x6FFFFFFF`:

- **On Arm Cortex-M33:** two overlapping ARMv8-M MPU regions cover the 256 MB
  window; every load, store, FPU load/store (`vldr`/`vstr`), or exclusive atomic
  (`ldrex`/`strex`) raises a synchronous **`MemManage`** fault before hitting
  the bus.
- **On Hazard3 RISC-V:** two locked M-mode NAPOT PMP entries mark the same
  256 MB window No-Access, raising synchronous Load/Store access faults
  (`mcause = 5` / `7`).

Inside the fault handler, `libtlb_smmu` decodes the faulting Thumb-2 or
RV32I/RV32C instruction, translates the virtual address to a resident 4 KB SRAM
frame (paging in from PSRAM or microSD if needed), emulates the exact memory
access, advances `PC`, and returns seamlessly to user C/C++ code.

## 2.2 2-Level Demand Page Tables (`L1 → L2`)

A flat page table for 256 MB (`65,536 × 8 B`) would consume 512 KB of SRAM —
almost the entire chip. Like Linux and Arm Cortex-A, `libtlb_smmu` splits the
table into two levels:

- **L1 Directory (`1 KB` per address space):** 256 pointers, each representing
  a 1 MB chunk.
- **L2 Page Tables (`2 KB` each, 256 PTEs):** allocated **lazily on first
  touch** from a shared pool of 256 L2 tables (`512 KB`) placed in external
  QSPI PSRAM (`0x11000000`). Result: **0 bytes of SRAM** spent on L2 tables,
  and a `192 MB` sparse `tlb_mmap()` completes in microseconds.

## 2.3 Per-Core 32-Entry ASID Software TLB & Zero-IPI Shootdown

Walking `L1 → L2` in PSRAM on every trapped access costs ~4 µs. Each CPU core
therefore keeps a **32-entry, 2-way set-associative Software TLB** (`16 sets ×
2 ways`) in zero-wait-state SRAM, tagged with **`(ASID, VPN)`**:

- **No TLB flush on context switch:** because each process carries a unique
  16-bit ASID, µOS++ IIIe SMP thread switches leave both cores' TLBs intact.
- **Zero-IPI cross-core shootdown:** all page-table mutations (`tlb_munmap`,
  `tlb_mprotect`, Clock-LRU eviction) hold RP2350 hardware **SIO spinlock 31**.
  Because both cores' Software TLBs live in shared SRAM, the mutating core
  clears stale entries in **both** Core 0 and Core 1 TLBs directly — no
  inter-processor interrupts required.

## 2.4 Three-Tier Physical Memory Hierarchy

| Tier | Physical Medium | Capacity | Role & Throughput |
|---|---|---:|---|
| **Tier 1 (Hot)** | Internal SRAM | `128 KB` (`32 × 4 KB` frames) | Resident active pages, Clock-LRU eviction |
| **Tier 2 (Fast Swap)** | Uncached QSPI PSRAM (`0x15100000`) | **`7 MB`** (`1,792` slots) | Auto-tuned **125.0 MHz** QMI (`CLKDIV=2`, centered `RXDELAY`, 64 KB DMA-verified at boot) + **RP2350 32-bit DMA CH0**: **56.3 MB/s wr (`71 µs`) / 44.9 MB/s rd (`89 µs`)** on ARM; **54.1 / 43.5 MB/s** on RISC-V |
| **Tier 3 (Cold Swap)** | microSD MBR Partition 2 (`0x82`) | **`1 GB`** (`262,080` slots) | Automatic spill when working sets exceed 7 MB; **SPI1 @ 41.66 MHz** default (**3.44 MB/s rd / ~2.0–2.5 MB/s wr**), or opt-in **PIO0 4-bit SDIO @ 41.66 MHz** (**4.93 MB/s rd / 2.7 MB/s wr**) |

`swap_alloc_l()` always fills the 7 MB PSRAM bitmap first (`__builtin_ctz`) and
spills to microSD only above 7 MB. Workloads up to 7 MB run with **zero microSD
wear**.

## 2.5 Kernel C++ Virtual Memory & POSIX Virtual-Memory API

- **Linker-placed globals (`TLB_VRAM_BSS` / `TLB_VRAM_DATA`):** linker scripts
  define a `VRAM` region (`0x60000000`, `256M`, `NOLOAD` for `.vram_bss`),
  allowing multi-megabyte C/C++ arrays (e.g. `static float A[2000][2000]`)
  without overflowing Flash or SRAM.
- **Transparent `new[]` / `delete[]`:** a hybrid µOS++ `pmr::memory_resource`
  routes small allocations (`< 8 KB`) to SRAM and large allocations (`>= 8 KB`)
  to `tlb_vmalloc_global()` with automatic trailing 4 KB guard pages.
- **POSIX VM & Shared Memory IPC (`tlb_smmu/include/tlb_smmu/posix.h`):** `tlb_mmap`,
  `tlb_munmap`, `tlb_mprotect`, `tlb_msync`, `tlb_madvise`, `tlb_vmalloc`,
  `tlb_vfree`, plus **named shared memory** (`tlb_shm_open`/`close`/`unlink`)
  in the global ASID-0 window `0x6FF00000`–`0x6FFFFFFF` (1 MB) visible at the
  exact same virtual address to all Arm and RISC-V apps.

## 2.6 Mechanics & Operation Diagram (With a Real Worked Example)

Every virtual address inside `0x60000000`–`0x6FFFFFFF` splits cleanly into an
8-bit L1 index, an 8-bit L2 index, and a 12-bit byte offset inside a 4 KB page:

```text
32-bit Virtual Address (example: va = 0x60205028)
+----------+------------+------------+------------------+
| [31:28]  |  [27:20]   |  [19:12]   |      [11:0]      |
|   0x6    |  L1 index  |  L2 index  |   Page offset    |
| (window) |  0..255    |  0..255    |   0..4095 bytes  |
|  256 MB  |  (1 MB ea) |  (4 KB ea) |  (inside 4 KB)   |
+----------+------------+------------+------------------+
           \___________  ___________/
                       \/
     VPN = (va - 0x60000000) >> 12  (16 bits: 0..65535)
       0x60000000..0x6FEFFFFF -> private process (ASID 1..65535)
       0x6FF00000..0x6FFFFFFF -> global POSIX SHM (ASID 0)
```

End-to-end operation from hardware trap through Soft-TLB, 2-level walk,
Clock-LRU eviction, zero-IPI shootdown, and 3-tier swapping:

```text
  CPU executes: vldr s0, [r1]   (r1 = 0x60205028)
        |
        v
  [1. HARDWARE TRIPWIRE]  MPU (ARM) / locked PMP (RV32) traps fault
        |                 (Core 1 guest forwards via 0x2007F000 RPC)
        v
  [2. DECODE & LOCK]  Extract va, size, op, ASID, cpu; take SIO lock 31
        |
        v
  [3. PER-CORE SOFT-TLB (SRAM, 16 sets x 2 ways = 32 entries)]
      set = (VPN ^ (VPN >> 4) ^ ASID) & 0xF
      tag = (ASID << 16) | VPN
        |
        +---[ HIT ~2.12 us ]------------------------------------+
        |                                                       |
        v [ MISS ]                                              |
  [4. 2-LEVEL PAGE WALK]                                        |
      l2  = space->l1[L1]  (SRAM -> lazy 2 KB L2 in PSRAM)      |
      pte = &l2->pte[L2]   (RESIDENT / ZERO / SWAPPED(slot S))  |
        |                                                       |
        +---[ RESIDENT in SRAM ]------------------------+       |
        |                                               |       |
        v [ ZERO or SWAPPED(S) ]                        |       |
  [5. ALLOCATE / EVICT 1 OF 32 SRAM FRAMES (CLOCK-LRU)] |       |
      a) Clear REF bits until victim frame V has REF=0  |       |
      b) Zero-IPI shootdown: clear V in Core 0 & 1 TLBs |       |
      c) If V dirty -> swap_alloc_l() picks slot D:     |       |
         - D in 0..1791  -> 7 MB PSRAM DMA (~71 us)     |       |
         - D >= 1792     -> 1 GB SD SPI1   (~2.1 ms)    |       |
        |                                               |       |
        v                                               |       |
  [6. POPULATE FRAME F]                                 |       |
      - Demand-zero: memset(F, 0, 4096)                 |       |
      - Swap-in S < 1792:  PSRAM DMA 125 MHz (~89 us)   |       |
      - Swap-in S >= 1792: microSD SPI1 42M  (~1.16 ms) |       |
        |                                               |       |
        +-----------------------------------------------+       |
        v                                                       |
      Insert (tag, frame_ptr, prot) into G.tlb[cpu][set]        |
        |                                                       |
        +-------------------------------------------------------+
        v
  [7. EMULATE & RESUME]  phys = frame_base + offset (real SRAM)
      Do load/store/FPU/atomic, unlock SIO 31, PC += len, return!
```

**Real worked example (`MAT-ARM.BIN`, `ASID = 3`, Core 0, `va = 0x60205028`):**

1. **Bit split:** `rel = 0x00205028` → `VPN = 0x0205` (page 517), `L1 = 2`,
   `L2 = 5`, `offset = 0x028` (byte 40), `tag = 0x00030205`,
   `set = (0x0205 ^ 0x0020 ^ 0x0003) & 0xF = 6`.
2. **Fast path (TLB hit, `~2.12 µs`):** `G.tlb[0][6]` matches `0x00030205` →
   SRAM frame #17 (`0x20021000`). The handler reads 4 bytes from
   `0x20021028` into `s0`, advances `PC += 4`, and returns with zero PSRAM or
   SD traffic.
3. **Cold swap path (TLB miss + all 32 SRAM frames full):**
   - Page walk reads `space->l1[2]` (SRAM) → L2 table at `0x11001800` (PSRAM)
     → `pte[5]` = `SWAPPED(slot 412)` (`412 < 1792` → PSRAM `0x1529C000`).
   - Clock-LRU picks dirty victim frame #17 (`0x20021000`, `VPN = 0x0014`),
     shoots down `0x00030014` in both Core 0 and Core 1 TLBs, allocates free
     fast-tier PSRAM slot #519 (`0x15307000`), and **DMA CH0** writes 4 KB at
     125 MHz in **`71 µs`** (or spills to microSD Partition 2 slot `>= 1792`
     if >7 MB is swapped out).
   - **DMA CH0** reads slot #412 (`0x1529C000 → 0x20021000`) in **`89 µs`**,
     marks `pte[5]` resident, inserts `0x00030205` into `G.tlb[0][6]`, loads
     `s0` from `0x20021028`, and resumes (`~160 µs` total vs `~3.3 ms` on SD).
   - When `MAT-ARM.BIN` calls `sys->vread(0x60205000, stack_tile, 2500)`, this
     lookup runs **once** for the whole 2,500-byte tile instead of 625 traps.

## 2.7 How the 1 GB microSD Swap Works

When total swapped-out memory exceeds the 7 MB PSRAM fast tier (for example
during `vtest` 16 MiB or `VMEM.BIN` 16 MB), `libtlb_smmu` seamlessly spills
cold 4 KB pages onto a dedicated raw partition on the onboard microSD card:

```text
microSD Card (4 MiB-aligned 2-Partition MBR, e.g. 32 GB SDHC/SDXC)
+--------+-----------------------------------+--------------------------+
| MBR    | Partition 1: FAT32 (type 0x0C)    | Partition 2: Raw Swap    |
| LBA 0  | Starts at LBA 8192 (4 MiB)        | type 0x82, 1,024 MiB     |
| 512 B  | Seeded .BIN apps, user files      | Auto-found at boot!      |
+--------+-----------------------------------+--------------------------+
                                                         ^
Unified 32 KB Swap Bitmap (262,144 bits = 1,024 MiB total):
  Slots      0 ..   1,791  ->  7 MB PSRAM (0x15100000, DMA CH0, 125 MHz)
  Slots  1,792 .. 262,143  ->  1,017 MB microSD Partition 2 (cold spill)
                               soff = (slot - 1792) * 4096
                               LBA  = part2_lba + (soff >> 9)  [8 secs]
```

**How it operates step by step:**

1. **Zero-FS-corruption MBR discovery at boot (`backend_sdcard.cpp`):** the
   driver reads Sector 0 (MBR), checks `0x55AA`, and scans the four primary
   entries for Linux swap (`type == 0x82`, `>= 16 MiB`). It locks onto
   `part2_lba` (capped at `1,024 MiB`), leaving Partition 1 (`FAT32`, mounted
   by `fat32.cpp`) completely untouched by paging traffic.
2. **32 KB unified swap bitmap (`g_swap_bitmap[8192]`):** tracks all
   `262,144` × 4 KB slots (`1 bit/slot`). On every dirty eviction,
   `swap_alloc_l()` always checks PSRAM slots `0..1,791` first via
   `__builtin_ctz`. Only when all 7 MB of PSRAM are full does a **circular
   rover** (`G.swap_hand`) allocate across SD slots `1,792..262,143`, spreading
   writes evenly across the partition on top of the card's internal FTL.
3. **One multi-block transfer per 4 KB page:** each 4 KB page equals exactly
   **8 consecutive 512-byte sectors** (`LBA = part2_lba + (soff >> 9)`),
   transferred in a single SD transaction:
   - **Swap-in (read):** `CMD18` (Read Multiple Block) + `CMD12` (Stop) —
     `~1.16 ms` (`3.44 MB/s`) on default 41.66 MHz SPI1, or `~0.81 ms`
     (`4.93 MB/s`) on opt-in PIO0 4-bit SDIO.
   - **Swap-out (write):** `CMD25` (Write Multiple Block) + `0xFD` stop token —
     `~1.6–2.1 ms` (`~2.0–2.5 MB/s`) on SPI1, or `~1.5 ms` (`2.7 MB/s`) on
     PIO0 4-bit SDIO.
   - **Zero XIP stall & live LED:** the microSD slot sits on dedicated
     Waveshare RP2350-PiZero pins (`GPIO 30=SCK`, `31=CMD/MOSI`, `40=D0/MISO`,
     `41=D1`, `42=D2`, `43=D3/CS`) driven by hardware `SPI1` (`0x40088000`) —
     completely independent of QSPI Flash/PSRAM. `GPIO 5` flickers at `~20 Hz`
     strictly during SD transfers and stays dark whenever workloads fit inside
     the 7 MB PSRAM tier.
4. **Immediate reclamation, reboot reset & one-time card setup:** when an app
   calls `munmap`/`vfree` or exits, `swap_free_l()` clears its bitmap bits in
   both tiers (`free` returns to `0 KB` used). On every reboot, `tlb_init()`
   zeroes the entire 32 KB swap bitmap (freeing all 1 GB instantly) and
   `tlb_sd_clean_swap()` scrubs the first and last 64 KB of Partition 2
   without touching Partition 1 (FAT32). To prepare a blank card once on Linux:

```sh
sudo scripts/format-sdcard.sh /dev/sdX 1024
```

# 3. Dual-Root Heterogeneous SMP OS & POSIX-Style Shell

## 3.1 One Source File, Two Boots (`ARM Root` or `RISC-V Root`)

`tests/rp2350-unix-lite/main.cpp` compiles for either ISA (`__riscv`
selects `ROOT_RV = 1`):

- **ARM root (`rp2350-arm:/# `):** 2× Cortex-M33 running µOS++ IIIe SMP from
  SRAM. Arm apps (`UPIC`) run natively as unpinned SMP threads across both
  cores (`AFF=0+1`). Launching a RISC-V app (`URV3`) takes Core 1 offline via
  `scheduler::cpu_online(1, false)`, loads the 2.8 KB Hazard3 guest supervisor
  (`rv_sup.bin` at `0x2007E000`), sets `ARCHSEL = 0x2`, resets Core 1, and
  serves its syscalls/VRAM traps through the shared `0x2007F000` mailbox. When
  the last RISC-V app exits or is killed, Core 1 automatically switches back to
  Cortex-M33 SMP.
- **RISC-V root (`rp2350-riscv:/# `):** 2× Hazard3 RV32 running µOS++ IIIe SMP
  from XIP Flash. RISC-V apps run natively on both cores; Arm apps hot-switch
  Core 1 to Cortex-M33 via the `arm_sup.bin` supervisor (`0x2007A000`, 20 KB with the C++ runtime of ARM guests;
  `ARCHSEL = 0x1`) and switch back automatically when done.
- **Zero thread pinning:** no user or kernel thread is ever pinned to Core 0;
  µOS++ wake placement dispatches woken threads to idle peer cores via IPI.

## 3.2 Interactive Shell Commands

The shell provides full line editing (arrow keys, Home/End, Delete, 16-entry
history, `Ctrl-C`, `Ctrl-L`) and non-blocking multitasking for up to **4
concurrent processes** (`kMaxProcs = 4`):

| Group | Commands | Purpose |
|---|---|---|
| Files (FAT32 Part 1) | `ls`, `cat <f>`, `write <f> <txt>`, `rm <f>` | Inspect and edit files on the SD card |
| Host file transfer | `rx <f> <sz>`, `tx <f>` | CRC32-checked UART0 upload/download (`xfer.py`) |
| Process control | `exec <bin>`, `spawn <b1..b4>`, `ps`, `kill <id\|name\|all>`, `wait` | Launch any mix of ARM + RV32 binaries; prompt returns immediately |
| Memory & IPC | `free`, `shm [rm\|clear]`, `vtest`, `sdbench` | Live SRAM/PSRAM/SD/TLB counters, SHM segments, 16 MiB `new[]` test, 256 KB SD + PSRAM DMA benchmark |
| System & terminals | `uname`, `arch`, `mux [on\|off]`, `help`, `exit` | Root ISA/clocks, live `ARCHSEL_STATUS` & switch count, framed mux mode |

# 4. Multiplexed Multi-Window Terminals (`mux.py`, `term.py`, `xfer.py`)

## 4.1 One UART Wire, Up to 8 Dynamic App Windows

The RP2350 has a single 115200 8N1 serial link (UART0 on `GPIO0`/`GPIO1`)
bridged to Linux via the XV-Link CMSIS-DAP probe (`/dev/ttyACMx`). Terminal
channels are completely decoupled from CPU count:

- **Channel `0`:** always the root shell (`rp2350-arm:/# ` or
  `rp2350-riscv:/# `).
- **Channels `1..8`:** assigned lazily on the **first** `puts`/`getc` call of
  an app (ARM or RISC-V) and closed automatically on exit or `kill`. Headless
  apps (like `QUIET.BIN`) open **zero** windows.
- **Atomic framing (`mux on`):** frames are bracketed by ASCII `RS` (`0x1E`)
  and `US` (`0x1F`) under RP2350 SIO spinlock 1 so dual-core prints never
  interleave:
  - Board → PC: `<RS><ch><text><US>` (data), `<RS>O<ch><pid>:<name><US>`
    (open pane), `<RS>C<ch>[K:]<exit><US>` (close pane).
  - PC → Board: plain bytes go to the root shell; `<RS>I<ch><keys><US>` routes
    keystrokes directly into app `<ch>`'s 64-byte stdin ring (`sys->getc()`).

## 4.2 Host Views & XV-Link Probe Reliability Fixes

- **Split-screen TUI (`./shell.sh --root arm --mux`):** left pane = shell,
  right stack = live app windows; switch keyboard focus with `Ctrl-W`, `F2`, or
  mouse click; `Ctrl-K` clears exited panes; `Ctrl-]` quits cleanly (sends
  `mux off`).
- **Linux PTYs (`./shell.sh --root riscv --pty`):** exposes `/tmp/rp2350-root`
  and dynamic `/tmp/rp2350-tty1..N` for standard terminal tools (`screen`,
  `tio`, `cat`).
- **Plain terminal (`./shell.sh --root arm` / `--attach`) & file transfer
  (`--push` / `--pull` / `--cmd`):** exclusive `TIOCEXCL` serial access via
  `term.py` and `xfer.py`.
- **XV-Link (`0416:5951`) 1 KB ring-buffer fix:** if >1 KB arrives while
  `/dev/ttyACMx` is closed, XV-Link's internal CDC-ACM ring wraps by 1 KB
  because Linux `cdc_acm` skips USB `SET_LINE_CODING` when reopening at cached
  `115200`. All host tools (`mux.py`, `term.py`, `xfer.py`) automatically
  bounce **`9600 → 115200`** on open to force `SET_LINE_CODING` and reset the
  probe to 0-byte lag, `main.cpp` pauses 2 s before printing in `INTERACTIVE_SHELL=ON`
  builds, and `shell.sh` auto-detects `/dev/serial/by-id/*XV-Link*`.

# 5. Building, Flashing & OpenOCD Workflow

## 5.1 Everyday Launcher (`shell.sh`)

```sh
cd micro-os-tlb-smmu-elf
xpm install                          # once: compilers + OpenOCD (Section 5.3)
scripts/clone-deps.sh                # once: fetch µOS++ (Section 5.3)

./shell.sh --root arm --mux          # ARM root (PSRAM DMA + SPI1 42M)
./shell.sh --root riscv --mux        # RISC-V root (same defaults)
./shell.sh --root arm                # plain terminal (full boot log)
./shell.sh --root arm --sdio         # opt-in PIO 4-bit SDIO @ 41.66M
./shell.sh --mux                     # attach split-screen UI (no flash)
./shell.sh --push MYAPP.BIN          # upload custom app over UART0
```

## 5.2 How OpenOCD Safely Flashes Both ARM and RISC-V Images

Switching between ARM and RISC-V firmware uses a **two-step OpenOCD sequence**
through the XV-Link CMSIS-DAP probe (`0416:5951`, SWD 2 MHz, `FLASHSIZE
0x1000000`, executed automatically by `shell.sh`):

```sh
# Step 1: Hardware rescue reset (works even if board is running RISC-V)
openocd \
  -f interface/cmsis-dap.cfg -c "cmsis-dap vid_pid 0x0416 0x5951" \
  -c "adapter speed 2000" -c "set FLASHSIZE 0x1000000" \
  -c "set RESCUE 1" \
  -c "gdb port disabled" -c "telnet port disabled" -c "tcl port disabled" \
  -f target/rp2350.cfg -c "init; shutdown"

# Step 2: Force ARCHSEL=0, pulse PROC1 reset, program + verify, run
openocd \
  -f interface/cmsis-dap.cfg -c "cmsis-dap vid_pid 0x0416 0x5951" \
  -c "adapter speed 2000" -c "set FLASHSIZE 0x1000000" \
  -c "set USE_CORE { cm0 cm1 }" -c "set USE_SMP 0" \
  -c "gdb port disabled" -c "telnet port disabled" -c "tcl port disabled" \
  -f target/rp2350.cfg \
  -c "init" \
  -c "targets rp2350.cm0; halt; mww 0x40120158 0; \
      mww 0x40018004 0x01000000; mww 0x40018004 0; \
      rp2350.cm1 arp_examine" \
  -c "reset init" -c "program $ELF verify" -c "reset run" -c "shutdown"
```

**What each step does:**

1. **Rescue reset (`set RESCUE 1`):** halts RP2350 in its boot ROM so the Arm
   debug ports are reachable even if the chip was previously running Hazard3
   RISC-V.
2. **Clean dual-core program:** halts `rp2350.cm0`, forces `ARCHSEL = 0`
   (`mww 0x40120158 0`), pulses `PSM_FRCE_OFF.PROC1` (`0x40018004` bit 24) so
   Core 1 re-attaches cleanly (`rp2350.cm1 arp_examine`), then runs
   `reset init; program $ELF verify; reset run; shutdown`.
   - *RISC-V note:* right after `reset run`, a RISC-V `IMAGE_DEF` switches the
     cores to Hazard3 and drops the Arm DAP, so OpenOCD exits with status 1
     even though flashing succeeded; `shell.sh` checks for `Verified OK` in
     OpenOCD's log.
3. **Automated semihosting run & live SWD inspection:** `run.sh` of the wider tree (`mmu/tlb_smmu/tests/rp2350-unix-lite/run.sh`)
   (in the original `mmu/tlb_smmu/tests/` tree, not in this folder) replaces `-c "reset run"` with `-c "reset init" -c "targets rp2350.cm0"
   -c "arm semihosting enable" -c "resume"` for `INTERACTIVE_SHELL=OFF` ARM tests.
   Live status can also be read non-intrusively via `mdw` on `ARCHSEL_STATUS`
   (`0x4012015C`) or `UART0` registers (`0x40070018..30`).

## 5.3 Configuration & Building (Board Shell, Kernel & Userland Apps)

Everything builds with CMake. µOS++ IIIe SMP comes from
`scripts/clone-deps.sh`: it clones, once, only the packages the two roots use
from `github.com/dan-maio` into `build/xpacks/@micro-os-plus/`:
- the kernel `micro-os-plus-iii` (branch `smp-2026-11-27`), with the local
  `cpu_online()` and wake-placement patches of `patches/micro-os-plus-iii/`;
- `micro-os-plus-iii-cortexm`, `-riscv` and `-devices-rp2xxx` (branch `smp`).

The compilers and OpenOCD are xPacks, pinned in `package.json`: Arm GCC
`15.2.1-1.1.1`, RISC-V GCC `15.2.0-1.1` and OpenOCD `0.12.0-7.1`. `xpm
install` links them into `xpacks/.bin/`, so the project has no
machine-specific paths. One preset per root selects the toolchain and the
build folder, with `xpacks/.bin` first in `PATH`:

```sh
cmake --preset arm   && cmake --build --preset arm     # build/arm/rp2350-unix-lite.elf
cmake --preset riscv && cmake --build --preset riscv   # build/riscv/rp2350-unix-mixt-rv.elf
```

`shell.sh` runs these commands itself. The options are CMake cache variables,
given with `-D` at configure time. Changing one reconfigures the root's
folder, and CMake recompiles only what the change affects:

| Option (`-D`) | Default | Effect |
|---|---|---|
| `SYS_KHZ` | `250000` | RP2350 system clock (`250 MHz`); PSRAM QMI auto-tunes to `125 MHz` |
| `SD_PIO_SDIO` | `OFF` (`--spi`) | `OFF` = hardware `SPI1` (default, zero power-cycle quirks); `ON` = opt-in `PIO0` 4-bit SDIO (`--sdio`) |
| `SD_SPI_MHZ` | `42` (`41.66 MHz`) | microSD bus clock (`25`, `32`, or `42` MHz) |
| `INTERACTIVE_SHELL` | `ON` (presets, `shell.sh`) | `ON` = run the boot self-test (72 checks with the 16 built-in apps) then open interactive board shell; `OFF` = automated exit via `run.sh` |
| `FRAMES_KB` | `128` | Resident SRAM frame pool (`32 × 4 KB` frames) |
| `UNIX_SWAP_KIND` | `TLB_SWAP_TIERED` | 7 MB PSRAM fast swap + 1 GB microSD cold spill (override with `-DEXTRA_DEFS=UNIX_SWAP_KIND=TLB_SWAP_SDCARD` or `TLB_SWAP_PSRAM`) |

**What one root build compiles (µOS++-style INTERFACE libraries):**

1. **µOS++ IIIe SMP:** `micro-os-plus::iii` (the kernel), plus
   `micro-os-plus::cortexm-rp2350` and `micro-os-plus::soc-rp2350` (ARM root)
   or `micro-os-plus::riscv` (RISC-V root). The board target
   `micro-os-plus::board` is in `cmake/board-rp2350-arm.cmake` /
   `cmake/board-rp2350-riscv.cmake`. It holds the kernel's
   `tests/platforms/cortexm-pico2` / `riscv-pico2` files, the pins, the clock
   and the CPU flags.

2. **MMU library `tlb-smmu::tlb-smmu`** (`tlb_smmu/CMakeLists.txt`): the
   sources for the root's ISA (`tlb_mpu.c` + `tlb_fault_m33.S`, or
   `tlb_pmp_rv.c`), plus the SD backend chosen by `SD_PIO_SDIO`. They are
   compiled into the image; there is no `.a`. The linker script finds their
   objects by path (`*/tlb_smmu/src/*`) and puts that code in SRAM.

3. **Opposite-ISA guest supervisor:** compiles `rv_sup.bin` (with
   `riscv-none-elf-gcc`, for ARM root) or `arm_sup.bin` (with
   `arm-none-eabi-gcc`, for RISC-V root) and embeds it as a C array.

4. **All 16 userland apps (8 Arm + 8 RISC-V):** `cmake/guest-apps.cmake`
   compiles every `.c` app in `apps/`, `apps_rv/` and `solver/` with both
   compilers, using `apps/app.ld` and `apps_rv/app_rv.ld`. It extracts the raw
   `.BIN` binaries (`<= 8 KB`). Then `cmake/seed-apps.py` packs them into
   `build/<root>/gen/seed_apps.h` (`seed_apps_rv.h` for the RISC-V root), so
   the board seeds FAT32 Partition 1 at boot. Only the apps chosen with `APPS`
   / `EXTRA_APPS` are built in (`shell.sh`: none by default, all with `--all`).

5. **Board OS & shell ELF:** compiles `main.cpp` and `fat32.cpp` together
   with the libraries above. The result is `build/arm/rp2350-unix-lite.elf`
   (ARM root) or `build/riscv/rp2350-unix-mixt-rv.elf` (RISC-V root).

**Standalone app iteration without reflashing:** once the board shell is
running, you only recompile your single app `.c` file (Section 6.4) and upload
its `.BIN` live over UART0 with `./shell.sh --push MYAPP.BIN`, then run
`exec MYAPP.BIN` immediately in the shell.

## 5.4 Board OS / Shell Linker Scripts (`unix.ld` & `unix_rv.ld`)

Both roots (`rp2350-unix-lite/unix.ld` for ARM, `root-rv/unix_rv.ld` for
RISC-V) declare **three** `MEMORY` regions instead of the usual two, adding a
`256M` virtual region (`VRAM`) and reserving top SRAM for the opposite-ISA
guest supervisor + `0x2007F000` mailbox:

```ld
/* ARM root (unix.ld) — RISC-V root (unix_rv.ld) differs only in sizes */
MEMORY {
  FLASH (rx)  : ORIGIN = 0x10000000, LENGTH = 16M
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 504K /* RV32 root: 488K */
  VRAM  (rw)  : ORIGIN = 0x60000000, LENGTH = 256M /* virtual window! */
}

SECTIONS {
  .text : ALIGN(4) {
    KEEP(*(.vectors)) KEEP(*(.embedded_block))      /* IMAGE_DEF      */
    *(EXCLUDE_FILE(*/tlb_smmu/src/*) .text*)       /* cold code->XIP */
    *(.rodata*)                                     /* + seed_apps.h  */
  } > FLASH

  /* Hot trap/Soft-TLB engine & .psram_ram copied to 0-wait SRAM!     */
  .data : ALIGN(4) {
    __data_start__ = .;
    *(.data*) *(.sram_text*) *(.psram_ram)
    */tlb_smmu/src/*(.text .text.*)                 /* hot MMU in RAM */
    __data_end__ = .;
  } > RAM AT > FLASH

  .bss  : ALIGN(4)  { *(.bss*) *(COMMON) } > RAM
  .heap (NOLOAD)    : ALIGN(8) { . += 0x4000; } > RAM /* 16 KB SRAM   */
  .stack (NOLOAD)   : ALIGN(8) { . += 0x2000; } > RAM /* RV32: 2x8 KB */

  /* Virtual memory sections: 4 KB aligned, 0 bytes of SRAM at boot!  */
  .vram_data : ALIGN(4096) { *(.vram_data*) } > VRAM AT > FLASH
  .vram_bss (NOLOAD) : ALIGN(4096) {
    __vram_bss_start__ = .;
    *(.vram_bss*)                                   /* e.g. 16 MiB!   */
    __vram_bss_end__ = .;
  } > VRAM
}
```

**Why each piece matters:**

- **`.embedded_block` in `FLASH`:** carries the RP2350 `IMAGE_DEF` block telling
  the boot ROM whether to start both cores as Arm Cortex-M33 or Hazard3 RISC-V.
- **Top-of-SRAM reservation:** `RAM` stops at `504K` (`0x2007E000`) on the ARM
  root (leaving 8 KB for `rv_sup.bin`, mailbox, and stack) and at `488K`
  (`0x2007A000`) on the RISC-V root (leaving 24 KB for `arm_sup.bin`, mailbox,
  and stack).
- **Hot `libtlb_smmu` & `.psram_ram` in `RAM AT > FLASH`:** `EXCLUDE_FILE`
  moves `libtlb_smmu`'s fault handler and Soft-TLB into zero-wait-state SRAM
  for `~2.12 µs` TLB hits, and keeps `psram::init()` in SRAM so QMI direct-mode
  setup never stalls RISC-V Flash XIP.
- **`.vram_bss (NOLOAD) > VRAM`:** marks multi-megabyte virtual globals
  (`TLB_VRAM_BSS`, e.g. `16 MiB` in `vtest`) so OpenOCD never flashes 16 MiB of
  zeroes; at boot `tlb_uos_smp_init()` registers `[__vram_bss_start__ ..
  __vram_bss_end__]` as demand-zero virtual memory (`0 B` SRAM until touched).
- **Small `16 KB` `.heap`:** serves small RTOS/C++ objects (`< 8 KB`); anything
  `>= 8 KB` from `new[]` is routed automatically to `VRAM` by the hybrid
  `pmr::memory_resource`.

# 6. Userland App Development (ARM & RISC-V PIC Binaries)

## 6.1 Binary Format & Rules

Every app on FAT32 Partition 1 is a **flat, position-independent binary**
(`.BIN`, at most **8,192 bytes**) with **no C library** and **no mutable
globals**:

- **16-byte header (`upic_header_t`) at offset `0x00`:**
  `{ magic, entry_offset = 16, code_bytes = 0, flags = 0 }`, where `magic` is
  `UPIC_MAGIC` (`"UPIC"`) for Arm Cortex-M33 or `URV3_MAGIC` (`"URV3"`) for
  Hazard3 RISC-V. The kernel inspects `magic` to run the app natively or as a
  Core 1 guest — the app source does not need to know which root is booted.
- **Entry point at offset `0x10`:**
  `int app_entry (const unix_api_t* sys, uint32_t arg);`
- **Stacks & float:** 16 KB main stack (4 KB for a native app's optional second
  thread). Arm apps use hardware single-precision FPU (`-mfloat-abi=hard
  -mfpu=fpv5-sp-d16`); Hazard3 has no FPU, so RISC-V float apps link `-lgcc`.

## 6.2 App Linker Scripts (`apps/app.ld` & `apps_rv/app_rv.ld`)

Unlike the board OS, userland apps have **no fixed load address** — they are
linked at offset `0x00000000` into a flat binary that runs wherever the OS
copies it:

```ld
/* Arm Cortex-M33 PIC app (apps/app.ld) */
SECTIONS {
  . = 0x00000000;
  .header : { KEEP(*(.upic_header)) }           /* 16 B magic "UPIC" */
  .text : ALIGN(4) {
    *(.text.app_entry)                          /* entry at 0x10     */
    *(.text .text.*)
    *(.rodata .rodata.*)
    . = ALIGN(4);
  }
  /DISCARD/ : {
    *(.comment) *(.ARM.*) *(.note*) *(.eh_frame*) *(.bss*) *(.data*)
  }
}
```

```ld
/* Hazard3 RISC-V PIC app (apps_rv/app_rv.ld) */
ENTRY(app_entry)
SECTIONS {
  . = 0x00000000;
  .upic : {
    KEEP(*(.upic_header))                       /* 16 B magic "URV3" */
    . = 0x10;                                   /* pin entry to 0x10 */
    KEEP(*(.text.app_entry))
    *(.text .text.*)
    *(.rodata .rodata.* .srodata .srodata.*)
    . = ALIGN(4);
  }
  /DISCARD/ : {
    *(.comment) *(.riscv.attributes) *(.eh_frame*)
    *(.data*) *(.bss*) *(.sdata*) *(.sbss*)
  }
}
```

**Why each rule is there:**

- **`. = 0x00000000` + `-fPIC`:** generates pure PC-relative branches and
  constant loads with zero GOT or relocation tables — the kernel simply reads
  the `.BIN` from FAT32 into a process slot and calls `slot + 16` (`| 1` for
  Arm Thumb).
- **`KEEP(*(.upic_header))` + `. = 0x10`:** locks the 16-byte header at byte
  `0` and `app_entry()` at exact byte `16` (`0x10`), preventing `--gc-sections`
  or the compiler from reordering functions ahead of `app_entry`.
- **`/DISCARD/` of `.data*`/`.bss*` (and `.sdata*`/`.sbss*` on RISC-V):**
  enforces zero mutable globals and discards small-data sections (which on
  RISC-V depend on the kernel's `gp` register that apps do not own); apps keep
  working state on their 16 KB stack, in `sys->mmap()`/`vmalloc()`, or in
  `sys->shm_open()`.

## 6.3 The 27-Entry System-Call ABI (`unix_abi.h`)

| Category | Calls | Highlights |
|---|---|---|
| Terminal | `puts`, `put_hex`, `put_dec`, `getc`, `getc_nonblock` | First call opens an on-demand `mux.py` window |
| Virtual memory | `mmap`, `munmap`, `mprotect`, `vmalloc`, `vfree` | Up to 255 MB private space at `0x60000000`, auto-freed on exit |
| Bulk VRAM copy | `vread(va, dst, len)`, `vwrite(va, src, len)` | Copies whole 4 KB tiles/rows between VRAM and stack in one call (1 page lookup per page instead of 1 trap per float) |
| Shared memory & atomics | `shm_open`, `shm_close`, `shm_unlink`, `atomic_add` | Coherent 1 MB `0x6FF00000` IPC between Arm and RISC-V apps (under SIO spinlock 31) |
| Files, threads & control | `write_file`, `read_file`, `thread_create`/`join` (native), `getpid`/`getcpu`/`getasid`/`cycles`, `sleep_ms`, `yield`, `should_stop` | Check `should_stop()` for clean `kill`; yield/sleep in loops so guest apps share Core 1 cooperatively |

## 6.4 Compile & Deploy a Custom App in 3 Commands

```sh
# Arm Cortex-M33 PIC app (from tests/rp2350-unix-lite)
arm-none-eabi-gcc -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
  -fPIC -Os -ffreestanding -nostdlib -Wall -Wextra -std=gnu11 \
  apps/mytest.c -Tapps/app.ld -nostdlib -Wl,--build-id=none -o mytest.elf
arm-none-eabi-objcopy -O binary mytest.elf MYTEST.BIN

# Hazard3 RISC-V PIC twin (add -lgcc at the end if using float)
riscv-none-elf-gcc -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 \
  -fPIC -Os -ffreestanding -nostdlib -Wall -Wextra -std=gnu11 \
  apps_rv/mytest_rv.c -Tapps_rv/app_rv.ld -nostdlib -Wl,--build-id=none \
  -Wl,--no-warn-rwx-segments -o mytest_rv.elf
riscv-none-elf-objcopy -O binary mytest_rv.elf MYTEST-RV.BIN

# Upload live over UART0 and run on either root
cd ../..                           # back to micro-os-tlb-smmu-elf
./shell.sh --push tests/rp2350-unix-lite/MYTEST.BIN
./shell.sh --push tests/rp2350-unix-lite/MYTEST-RV.BIN
# rp2350-arm:/# spawn MYTEST.BIN MYTEST-RV.BIN
```

## 6.5 Built-In Showcase Apps (16 Binaries)

When built in (`shell.sh --all`, or `--apps`; CMake's default `APPS=all`),
every boot seeds these 8 Arm (`UPIC`) + 8 RISC-V (`URV3`) binaries onto FAT32
Partition 1: `HELLO`/`H-RV` (4 MB VRAM + file I/O), `QUIET`/`QUIET-RV`
(headless, zero windows), `CASE`/`CASE-RV` (interactive per-window keyboard
case-swap), `SMPAPP`/`SMP-RV` (2-thread 8 MB SMP verifier), `PROD`+`CONS` /
`PROD-RV`+`CONS-RV` (cross-ISA lock-free POSIX SHM ring on `ipc0`),
`VMEM`/`VMEM-RV` (16 MB swap stress), and `MAT-ARM.BIN` (6.4 MB tiled Block LU
on Cortex-M33 FPU, **23.6 s**) + `MAT-RV.BIN` (4.0 MB SOR on Hazard3 soft-float,
**13.4 s**).

# 7. Performance Optimizations & Measured Impact

Every major bottleneck between the initial single-tier prototype and the final
`hetero-mixt` build was measured on the Waveshare RP2350-PiZero (250 MHz) and
optimized step by step:

| Optimization | Before → Final Measured | Impact |
|---|---|---|
| **32-entry ASID Soft-TLB + PSRAM L2 pool + zero-IPI shootdown** | `4.52 µs` (1-entry), 64 KB SRAM flat PT → **`2.12 µs` hit**, `0 B` SRAM for L2 | **2.13×** faster hit; full 256 MB window |
| **Unpinned µOS++ SMP wake placement** (`AFF=0+1`) | `5/25` steps on Core 1 → **`23/25` steps** on Core 1 | True dual-core utilization |
| **Bulk VRAM copy (`vread`/`vwrite`) + Arm hw FPU** | 1 fault trap per `float` → 1 page lookup per 4 KB tile/row | Orders of magnitude fewer traps |
| **2-tier swap (`TLB_SWAP_TIERED`: 7 MB PSRAM + 1 GB SD)** | ~40 s boot, minutes/solver → **~6 s boot**, `0` SD wear `<= 7 MB` | **6.5×** faster boot |
| **Auto-tuned 125 MHz QMI PSRAM + 32-bit DMA CH0** | ARM `199/258 µs` → **`71/89 µs` (`56.3 / 44.9 MB/s`)**; RV32 `271/358 µs` → **`74/92 µs` (`54.1 / 43.5 MB/s`)** | **2.8–2.9×** ARM / **3.7–3.9×** RV32 (**36×** vs 25 MHz SD) |
| **1000×1000 float solvers (`MAT-ARM` / `MAT-RV`)** | `33.7 s` / `15.2 s` (@ 62.5 MHz) → **`23.63 s` / `13.44 s`** (@ 125 MHz DMA) | **-30%** (`MAT-ARM`), `0` SD wear |
| **microSD `SPI1` 41.66 MHz (default) & opt-in `PIO0` 4-bit SDIO** | `2.23 MB/s` rd (@ 25 MHz SPI1) → **`3.44 MB/s`** SPI1 / **`4.93 MB/s`** PIO-SDIO | **1.54×** default / **2.21×** opt-in SDIO |
| **XV-Link `9600 → 115200` baud bounce + 2 s pause + auto-detect** | 1 KB CDC ring lag on fast 6 s boots → **0-byte lag** on `--mux` / `--pty` / plain | Reliable every flash & attach |

**Engineering notes from hardware testing:**

- **Why `SPI1` 41.66 MHz is default (with `--sdio` opt-in):** for any workload
  `<= 7 MB` (boot, `MAT-ARM`, `MAT-RV`, normal apps), 100% of swap stays in the
  **56 MB/s** PSRAM tier so SD speed makes no difference; for `> 7 MB` cold
  spill, 41.66 MHz SPI1 delivers `3.44 MB/s` reads with zero power-cycle
  quirks, while `--sdio` remains available whenever `4.93 MB/s` cold SD reads
  are wanted.
- **Why SPI1 DMA was not kept:** we benchmarked RP2350 DMA on `SPI1` 41.66 MHz
  and measured `1,163 µs` vs `1,164 µs` read — the hand-tuned pipelined PL022
  FIFO loop already saturates the SPI bus without RX-DREQ overrun risk.
- **What remains if pushing even further later:** adding DMA + table-driven
  4-lane CRC-16 to `backend_sdio_pio.cpp` (expected `~9–11 MB/s` cold SDIO
  reads) and background LRU cold-demotion from PSRAM to SD for `> 7 MB` working
  sets.

# 8. Further Reading in `docs/`

| Document | Focus |
|---|---|
| `../docs/SOFTWARE-MMU.md` | Original Cortex-M33 fault-trap SMMU design, instruction decoder, and single-tier benchmarks |
| `../docs/TLB-SMMU.md` | Full `libtlb_smmu` architecture: 2-level tables, 32-entry ASID Soft-TLB, POSIX VM/SHM API, SMP shootdown, and branch roadmap |
| `docs/TLB-SMMU-MIXT.md` | Complete plain-English handbook for `RP2350-UnixMixt`: ARM/RISC-V roots, `mux.py`, XV-Link probe notes, storage benchmarks, OpenOCD scripts, and writing apps |
| `../docs/RP2350-PIZERO-SDSWAP.md` | microSD MBR Partition 1 (FAT32) + Partition 2 (1 GB swap) formatting and hardware wiring |

# 9. Glossary

- **`ARCHSEL`:** RP2350 register (`0x40120158`) that chooses whether each of the two CPU sockets boots as Arm Cortex-M33 (`0`) or Hazard3 RISC-V (`1`) at its next reset; live state is read from `ARCHSEL_STATUS` (`0x4012015C`).
- **ASID (Address Space ID):** A 16-bit tag identifying a process's private virtual address space (`0` = global kernel/SHM, `1..65535` = private app). Lets both cores keep cached TLB entries across context switches without flushing.
- **Clock-LRU:** The page-replacement algorithm that picks which of the 32 SRAM frames to evict to swap when all frames are full, scanning frames in a ring and giving recently accessed pages a "second chance."
- **CMSIS-DAP / XV-Link:** The USB debug probe (`0416:5951`) providing both SWD flashing/debugging and a USB-to-UART serial bridge (`/dev/ttyACMx`).
- **DMA (Direct Memory Access):** RP2350 hardware engine (`0x50000000`) that copies blocks of memory without CPU loops. Channel 0 copies 4 KB swap pages between SRAM and 125 MHz PSRAM at up to 56 MB/s.
- **FAT32 (Partition 1):** Standard file-system partition on the microSD card storing the 16 seeded `.BIN` apps, user files, and logs (`ls`, `cat`, `write`, `rm`, `--push`, `--pull`).
- **Guest Supervisor:** A tiny (~3–4 KB) resident monitor (`rv_sup.bin` or `arm_sup.bin`) loaded into top SRAM when Core 1 switches to the opposite ISA; it runs guest apps cooperatively and forwards their syscalls and VRAM traps through the shared `0x2007F000` mailbox.
- **ISA (Instruction Set Architecture):** The machine-language "vocabulary" a CPU understands (its instructions, registers, and binary encoding). The RP2350 supports two different ISAs on the same silicon: **Arm Thumb-2** (Cortex-M33) and **RISC-V RV32** (Hazard3).
- **L1 / L2 Page Tables:** Two-level virtual-to-physical translation hierarchy: a 1 KB L1 directory per space points to 2 KB L2 tables (allocated lazily on first touch in PSRAM, `0 B` SRAM overhead), each mapping 1 MB (256 × 4 KB pages).
- **MMU / SMMU:** Memory Management Unit / Software MMU. Because RP2350 lacks a hardware MMU, `libtlb_smmu` emulates one in software by trapping accesses to `0x60000000`–`0x6FFFFFFF` and translating them in software.
- **MPU / PMP:** Hardware memory-protection units on Arm Cortex-M33 (MPU) and Hazard3 RISC-V (locked M-mode PMP), used here as an invisible "tripwire" that traps every access inside the 256 MB virtual window.
- **`mux` / `RS` & `US`:** Framed serial multiplexing mode (`mux on`) wrapping per-app terminal traffic in ASCII Record Separator (`0x1E`) and Unit Separator (`0x1F`) bytes so up to 8 app windows plus the root shell share one 115200 UART line cleanly.
- **`NOLOAD` / `.vram_bss`:** Linker-script section attribute placing multi-megabyte zero-initialized globals in the `0x60000000` virtual window without writing megabytes of zeroes into Flash or SRAM.
- **OpenOCD & `RESCUE`:** Host flashing/debugging tool talking SWD through the probe. Passing `set RESCUE 1` triggers RP2350's hardware rescue reset so Arm debug ports are reachable even after running a RISC-V image.
- **PIC (Position-Independent Code):** Machine code (`-fPIC`) that addresses functions and constants relative to `PC` with zero relocations, allowing the OS to copy any `.BIN` app into any process slot and execute it directly.
- **PIO 4-bit SDIO:** Opt-in RP2350 `PIO0` (`GPIOBASE=16`) driver (`--sdio`) driving all 4 microSD data lines (`DAT0..3`) in parallel at up to 41.66 MHz (`4.93 MB/s` read); requires one board power cycle when switching from SPI mode.
- **POSIX `mmap` / `shm`:** Unix-style virtual-memory API (`tlb_mmap`, `tlb_vmalloc`, `tlb_shm_open`) giving processes isolated 255 MB mappings plus a 1 MB named shared-memory region at `0x6FF00000` coherent across Arm and RISC-V.
- **PSRAM & QMI:** External 8 MB Quad-SPI pseudo-static RAM (APS6404 on GP47) driven by RP2350's QMI controller (`M1`), auto-tuned at boot to 125 MHz for L2 page tables (512 KB) and the 7 MB fast swap tier.
- **PTE (Page Table Entry):** An 8-byte record inside an L2 page table storing a 4 KB page's permissions, state (unmapped, resident in SRAM frame, or paged out to a swap slot), and backing location.
- **PTY (Pseudo-Terminal):** A virtual Linux terminal device (`/tmp/rp2350-root`, `/tmp/rp2350-tty1..N`) created by `mux.py --pty` so standard Linux terminal programs (`screen`, `tio`, `cat`) can attach to individual RP2350 apps.
- **`SET_LINE_CODING`:** USB CDC-ACM control request sent when serial baud/framing changes. Bouncing `9600 → 115200` on open forces Linux `cdc_acm` to send it, resetting XV-Link's internal 1 KB UART-RX ring buffer to 0-byte lag.
- **SIO Spinlock:** RP2350 hardware atomic lock (`0xD0000100 + 4*n`) shared by both cores across both ISAs: lock 0 = µOS++ scheduler, lock 1 = UART0 console, lock 31 = `libtlb_smmu` page tables & cross-ISA atomics.
- **SMP & Unpinned Threads:** Symmetric Multi-Processing (µOS++ IIIe SMP): one shared ready list served by both cores. Every thread has affinity `0+1` (unpinned) and migrates freely; wake placement dispatches woken threads to idle peer cores via IPI.
- **Soft-TLB & Shootdown:** Per-core 32-entry 2-way SRAM translation cache (`~2.12 µs` hit). On unmap/evict/mprotect, the mutating core clears stale entries directly in both cores' SRAM TLBs under SIO spinlock 31 (**zero-IPI shootdown**).
- **SPI1:** RP2350 PL022 hardware SPI controller driving microSD at 41.66 MHz (default: `3.44 MB/s` read, zero reset quirks).
- **SWD (Serial Wire Debug):** Two-wire debug interface (`SWCLK`/`SWDIO`) used by OpenOCD for flashing, semihosting (`run.sh`), and live memory reads (`mdw`).
- **`UPIC` / `URV3`:** 4-byte header magic numbers identifying Arm Cortex-M33 (`"UPIC"`) vs Hazard3 RISC-V (`"URV3"`) flat `.BIN` userland apps.
- **VPN (Virtual Page Number):** Upper bits of a virtual address (`(va - 0x60000000) >> 12`), identifying one 4 KB page inside the 256 MB virtual window (`0..65535`).
- **`vread` / `vwrite`:** Bulk syscalls copying a whole block (e.g. a 4 KB matrix row/tile) between VRAM and stack in one call, avoiding per-element traps.
- **XIP (Execute-In-Place):** Executing code directly from external QSPI Flash (`0x10000000`, via RP2350's XIP cache), keeping SRAM free for frames and apps.
