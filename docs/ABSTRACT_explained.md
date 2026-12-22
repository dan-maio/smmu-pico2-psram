---
title: "RP2350 Software MMU, Soft-TLB & Dual-Root Heterogeneous Unix-Lite OS"
subtitle: "Plain-English Technical Abstract: Virtual Memory, POSIX Shell, Multiplexed Terminals, OpenOCD Workflow, and Userland App Development"
date: "22 December 2026"
---

*This copy belongs to `micro-os-tlb-smmu-code-reloc-dyn`: paths are relative to that folder, and the OS is built with CMake on µOS++ IIIe SMP, fetched by `scripts/clone-deps.sh` (Section 5.3).*

*Branch purpose: `micro-os-tlb-smmu-code-reloc-dyn` is a copy of `micro-os-tlb-smmu-elf-opt-dyn-share-stream_reloc` implementing the Code-VMEM-SMMU design (`code-vmem-smmu.md`, §3.1.3.1 and §11): the portable executable-code arena core (`tlb_smmu/code_vmem.c`, header `tlb_smmu/include/tlb_smmu/code_vmem.h`, host test `tests/code-vmem/`, 191 checks), `code_arena_kb` in `os_config.json` (current `512`; `0` disables the arena/runtime), runtime code-manager/UsageFault/illegal-instruction hooks, `codetest` and `code [info|stats|limit|evict|reset]`, and the Flash-backed persistent `UNIX_CODE_PAGED` paged path for native and guest apps plus fixtures `tests/rp2350-unix-mixt/paged/` (`paged.c` direct entry and `paged_main.c` normal libunix `main()`/crt0, both ISAs): first `exec` stream-links directly into an `FK_APP` Flash extent (`dyn-share-objhdr-v5`) with a persistent per-page CRC-32 manifest verified on page-in and by `flash check`, later runs reuse the cached arena `code_base` span (`code_vmem_alloc_span_at`), fixed RO pages stay resident/pinned, RX page-ins stage Flash → 4 KB SRAM `s_code_stage` → cached PSRAM arena, LRU eviction/refill and BUSY retry are implemented, guest traps forward via `RV_RPC_CODE_FAULT`, and globals use a persistent PSRAM `Cache Data` block. Level-2A explicit overlays (`UNIX_CODE_OVERLAY`, `.overlay_pages`, `sys_overlay_load`, guest `RV_RPC_OVERLAY_LOAD = 31`, `code_vmem_remap_pages`) add a fixed overlay window and per-overlay Flash `FK_APP` entries (`overlay = 1`) with a guest `sup_halt_req` park during Flash writes; fixtures `paged-overlay-{arm,riscv}.elf` + `paged-ovl-{a,b}-{arm,riscv}.elf` prove A/B/A switching and cached reload. OS-decided dynamic process admission is implemented up to `MAX_PROC_SLOTS = 16`: process descriptors come from the SRAM pool, library windows (`lib_area_kb / lib_window_kb`, 8 by default) are allocated per library-using process, guest mailbox task IDs are decoupled from slots, `max_procs` is an optional cap (default 0), and `exec` returns clean errors for exhausted resources. Remaining future work: arbitrary-layout SCL page-aware loading, PSRAM/SD code backings, libraries inside paged apps and privileged-app hardware W^X (`code-vmem-smmu.md` §11).*

*Current configuration note: `os_config.json` sets `code_arena_kb = 512` (128 PSRAM pages). With the arena enabled the PSRAM swap tier is 5.0 MB ARM / 6.0 MB RISC-V and the shared SRAM arena is 384 KB / 96 frames ARM and 340 KB / 85 frames RISC-V. Figures described as "arena off" use `code_arena_kb = 0` (5.5 / 6.5 MB swap, 388 / 344 KB SRAM arena, 97 / 86 frames). Current all-ten-fixture (102 seeded files) kernel image ends: ARM `0x1028a784`, RISC-V `0x1029dc70`.*


*Codebase involved:*

- `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- `tlb_smmu/src/tlb_core.c`
- `tests/rp2350-unix-lite/main.cpp`
- `tests/rp2350-unix-mixt/`

*Explanation: This names a small Unix-like OS for the RP2350 microcontroller. Because the RP2350 has no hardware MMU, the OS implements virtual memory in software using a software TLB (“Soft-TLB”). “Dual-root” means the same OS can boot with either Arm Cortex-M33 or RISC-V Hazard3 as the main architecture, and “heterogeneous” means it can run apps from the other architecture too.*

*Codebase involved:*

- `mmu/docs/TLB-SMMU.md`
- `docs/TLB-SMMU-MIXT.md`
- `mmu/docs/SOFTWARE-MMU.md`
- `shell.sh`
- `mux.py`
- `term.py`
- `xfer.py`

*Explanation: This describes the document’s scope — it explains the virtual-memory engine, the shell, running several terminal windows over one serial port, flashing/debugging with OpenOCD, and writing user applications.*

# 1. Executive Summary

This project turns a **Raspberry Pi RP2350B microcontroller** (Waveshare
RP2350-PiZero: 520 KB SRAM, 16 MB QSPI Flash, 8 MB QSPI PSRAM, microSD slot,
**no hardware MMU**) running at **250 MHz** into a Linux-style virtual-memory
operating system (**RP2350-UnixMixt**)

*Codebase involved:*

- `tlb_smmu/src/tlb_mpu.c`
- `tlb_smmu/src/tlb_pmp_rv.c`
- `tlb_smmu/src/tlb_core.c`
- `tests/rp2350-unix-lite/main.cpp`
- `tests/rp2350-unix-mixt/root-rv/unix_rv.ld`

*Explanation: The board is a 250 MHz microcontroller with small on-chip SRAM, external Flash and PSRAM, a microSD slot, and no MMU. The project builds an OS called RP2350-UnixMixt on it that fakes Linux-style virtual memory using trap hardware and software emulation.*

that boots from a **single C++ codebase**
as either **2× Arm Cortex-M33 SMP** or **2× Hazard3 RISC-V SMP**,

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (`ROOT_RV`)
- `tlb_smmu/src/ports/rp2350_uos_smp.cpp`
- `tlb_smmu/src/ports/rp2350_uos_smp_rv.cpp`
- `CMakeLists.txt`, `CMakePresets.json`
- `cmake/board-rp2350-arm.cmake`, `cmake/board-rp2350-riscv.cmake`

*Explanation: One shared OS source (`main.cpp`) is compiled for either two Arm cores in symmetric multiprocessing mode or two Hazard3 RISC-V cores in SMP mode.*

while
transparently running apps compiled for the **other** architecture by
hot-switching Core 1 on the fly without rebooting.

*Codebase involved:*

- `tests/rp2350-unix-mixt/shared/guest_bridge.h`
- `arm_sup/arm_entry.S`
- `arm_sup/arm_sup.c`
- `tests/rp2350-unix-lite/rv_sup/rv_entry.S`
- `rv_sup.c`
- `main.cpp` (`ARCHSEL_NATIVE`/`ARCHSEL_GUEST`, `kOtpArchsel = 0x40120158`)

*Explanation: When an app has the opposite ISA from the booted root, the OS temporarily turns Core 1 into that ISA, runs a small guest supervisor there, and switches back afterwards — no reboot needed and the user just launches the app normally.*

Every process — whether Arm or RISC-V — sees a **255 MB private virtual
address space** (`0x60000000`–`0x6FEFFFFF`), **1 MB of global POSIX shared
memory** (`0x6FF00000`–`0x6FFFFFFF`), a **FAT32 filesystem**, and its own
**interactive terminal window** over a single 115200-baud UART wire.

*Codebase involved:*

- `tlb_smmu/include/tlb_smmu/tlb_smmu.h` (window geometry)
- `tlb_smmu/src/tlb_shm.c` (global SHM region)
- `tests/rp2350-unix-lite/fat32.cpp`
- `tests/rp2350-unix-lite/main.cpp` (`mux` framing)
- `tests/rp2350-unix-mixt/mux.py`

*Explanation: All apps, regardless of ISA, get the same virtual layout: 255 MB of private memory, a shared 1 MB IPC area at the top, files on FAT32, and a private terminal channel multiplexed over one serial UART.*

Every app is an **`.ELF` file**, the compiler's relocatable object, written
as a normal C or C++ program (`main (argc, argv)`, `printf`) with the small
C library libunix. The OS places and links it at `exec` (SCL's
`scl::reloc`). C++ apps of both ISAs get global objects, `new` / `delete`,
exceptions and RTTI on both roots. Apps share libraries (`.lib` files)
that `exec` finds from their symbols and links once per process slot into
flash, among them all of newlib (`libc-arm.lib`, `libc-riscv.lib`); a
self-contained library marked `.unix_share` is instead one global
fixed-VA SMMU-aliased library per ISA (Section 6).

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (`exec`, `elf_load`, `app_link`, the C++ runtime)
- `tests/rp2350-unix-lite/libunix/`, `tests/rp2350-unix-mixt/libs/`

*Explanation: An app is never linked to fixed addresses on the PC: the board does the final link when it starts the app, which is also when it finds and connects the shared libraries the app uses.*

The branch also implements an opt-in **executable code treatment layer**:
normal apps run from a streamed Flash XIP extent, `UNIX_CODE_IN_SRAM`
apps run wholly from one SRAM pool block, and **Code-VMEM**
(`UNIX_CODE_PAGED`) runs page-separated code from a 512 KB executable
PSRAM arena, loading 4 KB RX pages on demand from a persistent Flash
extent with per-page CRC-32 manifests, LRU eviction/refill and native or
guest fault forwarding. A paged app can reserve a trailing window and swap
read-only **Level-2A overlays** in place with `sys_overlay_load()`, so
logical code across overlay files can exceed the arena while only base +
one selected overlay occupies the span. Section 2.8 gives the mechanism and
limits; Section 6.7 gives build/run commands; `docs/code_vmem_plain_english.md`
is the plain-English version.

*Codebase involved:*

- `tlb_smmu/code_vmem.c`, `tlb_smmu/include/tlb_smmu/code_vmem.h`
- `tests/rp2350-unix-lite/main.cpp` (code manager, `paged_flash_spawn`, `paged_load`, `paged_overlay_load`, fault hooks, `codetest`/`code`)
- `tests/rp2350-unix-lite/unix_abi.h` (`UNIX_CODE_PAGED`, `UNIX_CODE_OVERLAY`, v2 `unix_needs_t`, `sys_overlay_load`)
- `tests/rp2350-unix-mixt/paged/`, `tests/code-vmem/`

*Explanation: Code placement is now a per-app choice rather than a single fixed policy. The normal cache path optimizes for arbitrary Flash-XIP apps and libraries, the in-SRAM flag keeps a small self-contained app entirely in a pool block, and Code-VMEM adds a managed executable PSRAM arena with trap-stub demand paging and per-page integrity checks. Overlays extend one paged app by reusing a fixed trailing window for multiple read-only images, keeping the active span bounded while allowing total logical code larger than the arena.*

| Capability | Design | Hardware-Verified Result (250 MHz) |
|----------------------|--------------------------------------|----------------------------------------|
| Virtual address window | 256 MB (`0x60000000`–`0x6FFFFFFF`), 4 KB pages | 255 MB private / ASID + 1 MB global SHM |
| Page tables & Soft-TLB | 2-level demand `L1 → L2` (PSRAM) + per-core 32-entry 2-way ASID TLB | `~2.12 µs` TLB hit (`2.13×` vs 1-entry cache), `0 B` SRAM for L2 |
| 3-tier memory backing | 64–384 KB SRAM cache ARM / 64–340 KB RISC-V (96/85 frames idle at current `code_arena_kb = 512`; 97/86 at arena off) + **5.0 / 6.0 MB PSRAM swap at current 512** (5.5 / 6.5 MiB at arena off; 1,400/1,656 usable 4 KB slots after top bitmap) + **1 GB microSD** | PSRAM **56.3 / 44.9 MB/s** (ARM), **54.1 / 43.5 MB/s** (RV32); SD **3.44 MB/s** SPI1 (default) / **4.93 MB/s** opt-in PIO 4-bit SDIO |
| Dual-root SMP + cross-ISA | Unpinned µOS++ IIIe SMP; live `ARCHSEL` Core 1 switch | boot self-test with all 58 apps and 34 libraries plus seeded paged/overlay fixtures: **348 checks** with four paged fixtures on ARM at 512 KB arena and **351** with all ten paged+overlay fixtures on RISC-V (341–342 with four paged fixtures; arena-off RISC-V 321); `mux.py` 19/19 and `test-shell.py` **54/54** on both roots with all ten fixtures |
| Code treatment (Code-VMEM) | Flash XIP streamed cache; `UNIX_CODE_IN_SRAM` whole-app pool block; `UNIX_CODE_PAGED` 512 KB PSRAM arena (128 × 4 KB pages) with persistent Flash extents/per-page CRC-32 + LRU eviction; `UNIX_CODE_OVERLAY`/`sys_overlay_load()` fixed window | host core test **191 checks / 0 failed**; both roots pass paged + overlay A/B/A, `code limit 4` LRU refill, kill/arena-full cleanup and `flash check` CRC; all-ten-fixture board suites **19/19** mux / **54/54** shell; RISC-V boot self-test **351 pass / 0 fail / 4 skipped** |
| Real 1000×1000 float solvers | `mat-arm.elf` (6.4 MB, hw FPU) & `mat-riscv.elf` (4.0 MB, soft-float) | **23.6 s** (`mat-arm`) & **13.4 s** (`mat-riscv`), `max\|x-x_true\| < 5e-6 PASS`, `0` SD wear |

*Codebase involved:*

- `TLB_PAGE_SHIFT` = 12 (4 KB pages) — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- `TLB_MAX_WIN`, `tlb_space_t` (256 MB window geometry / address-space struct) — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- `shm_region_base_l()` (global SHM region base) — `tlb_smmu/src/tlb_shm.c`

*Explanation: The virtual window is 256 MB divided into 4 KB pages; almost all is private per process (tagged by ASID), and the last 1 MB is globally shared.*

*Codebase involved:*

- `tlb_l2_table_t`, `tlb_space_t`, `TLB_SETS` = 16, `TLB_WAYS` = 2 — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- `tlb_lookup_l()`, `tlb_insert_l()` — `tlb_smmu/src/tlb_core.c`

*Explanation: Page tables are two levels; the second level is allocated only when needed and lives in PSRAM, so it uses no SRAM. Each CPU core caches 32 translations in a 2-way set-associative software TLB, making hits about 2.12 µs.*

*Codebase involved:*

- `tlb_smmu/src/tlb_core.c` (frames/swap)
- `src/backends/backend_memory.c` (PSRAM DMA CH0)
- `backend_tiered.c`
- `backend_sdcard.cpp` (SPI1)
- `backend_sdio_pio.cpp` (PIO SDIO)
- config in `tlb_smmu/include/tlb_smmu/uos_smp.h`

*Explanation: Memory is backed in three tiers: the SRAM arena's hot 4 KB frames (up to 96 ARM / 85 RISC-V at current `code_arena_kb = 512`, or 97 / 86 with arena off, when the process pool is empty; 16-frame / 64 KB floor), a PSRAM swap function using DMA (5.0 / 6.0 MiB nominal regions at current `code_arena_kb = 512`, or 5.5 / 6.5 MiB with arena off; 1,400 / 1,656 usable 4 KB slots after the top 32 KiB swap bitmap at that baseline), and a 1 GB microSD cold-swap tier. PSRAM is much faster than SD; SD has a default SPI mode and an optional 4-bit PIO SDIO mode.*

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (self-test and hetero switch)
- `ARCHSEL` handling in `main.cpp`
- `uos_smp.h`
- ports `rp2350_uos_smp.cpp` and `rp2350_uos_smp_rv.cpp`

*Explanation: Threads are not pinned to one core; µOS++ SMP schedules them on either core. Core 1 can be switched between ISAs at runtime through the `ARCHSEL` register. With `code_arena_kb = 512`, the full `--all` boot self-test passes 348 checks on ARM (1 skipped) with four paged fixtures and 341–342 on RISC-V with four paged fixtures; with all ten paged+overlay fixtures RISC-V passes **351 checks (4 skipped)**. The arena-off RISC-V `--all` passes 321 (4 skipped).*

*Codebase involved:*

- `tests/rp2350-unix-mixt/solver/mat_arm.c`
- `mat_rv.c`
- `mat_common.h`
- `tests/rp2350-unix-lite/unix_abi.h` (`vread`/`vwrite`)

*Explanation: Two real numerical workloads test the two ISAs: the Arm build uses hardware floating point, the RISC-V build uses software floating point. Both solve 1000×1000 problems, verify accuracy, and were measured within the 6.5 MB PSRAM tier (before the ARM root's tier became 5.5 MB for the app heap area), so the SD card is not written for swap.*

# 2. Virtual Memory: Software MMU (`libtlb_smmu`) & Soft-TLB Techniques

## 2.1 Hardware Trap Tripwire (No Hardware MMU Required)

The RP2350 has no hardware MMU, so `libtlb_smmu` turns hardware memory
protection into an invisible trap window covering `0x60000000`–`0x6FFFFFFF`:

*Codebase involved:*

- `tlb_smmu/src/tlb_mpu.c`
- `tlb_smmu/src/tlb_pmp_rv.c`
- `tlb_smmu/src/tlb_fault_m33.S`
- `tlb_smmu/src/tlb_core.c`

*Explanation: Since the chip cannot translate addresses in hardware, the library uses the memory-protection unit as a tripwire: every access in the 256 MB virtual window is deliberately blocked so the CPU faults into the library, which emulates the access.*

- **On Arm Cortex-M33:** two overlapping ARMv8-M MPU regions cover the 256 MB
  window; every load, store, FPU load/store (`vldr`/`vstr`), or exclusive atomic
  (`ldrex`/`strex`) raises a synchronous **`MemManage`** fault before hitting
  the bus.

*Codebase involved:*

- `tlb_smmu/src/tlb_mpu.c` (MPU RBAR/RLAR setup)
- `tlb_smmu/src/tlb_fault_m33.S`
- `tlb_smmu/src/tlb_emulate.c` (Handles ARM load/store/FPU/atomic instructions)

*Explanation: On Cortex-M33, the library programs two overlapping PMSAv8 MPU regions over the whole window and enables MemManage faults. Any memory instruction in that window faults immediately, so the handler gets a chance to resolve the virtual page before real bus access happens.*

- **On Hazard3 RISC-V:** two locked M-mode NAPOT PMP entries mark the same
  256 MB window No-Access, raising synchronous Load/Store access faults
  (`mcause = 5` / `7`).

*Codebase involved:*

- `tlb_smmu/src/tlb_pmp_rv.c`
- `tlb_smmu/src/tlb_emulate_rv.c`
- `tlb_smmu/src/ports/rp2350_uos_smp_rv.cpp`

*Explanation: On Hazard3, RISC-V physical-memory-protection entries in machine mode are locked so the window is No-Access. Accesses therefore cause synchronous load or store access faults (`mcause` 5 or 7), which the trap handler decodes and emulates.*

Inside the fault handler, `libtlb_smmu` decodes the faulting Thumb-2 or
RV32I/RV32C instruction, translates the virtual address to a resident 4 KB SRAM
frame (paging in from PSRAM or microSD if needed), emulates the exact memory
access, advances `PC`, and returns seamlessly to user C/C++ code.

*Codebase involved:*

- `tlb_smmu/src/tlb_emulate.c` (Thumb-2 decode/execute)
- `tlb_emulate_rv.c` (RV32I/C decode/execute)
- `tlb_core.c` (`tlb_touch_l`: page walk, frame, swap-in)
- `tlb_fault_m33.S` (exception frame save/restore)

*Explanation: The fault handler inspects the instruction that faulted, extracts its memory operation and address, finds or loads the backing SRAM page, performs the load/store on the real SRAM, skips past the faulting instruction by updating PC, and returns — so the program never knows it was trapped.*

## 2.2 2-Level Demand Page Tables (`L1 → L2`)

A flat page table for 256 MB (`65,536 × 8 B`) would consume 512 KB of SRAM —
almost the entire chip. Like Linux and Arm Cortex-A, `libtlb_smmu` splits the
table into two levels:

*Codebase involved:*

- `TLB_L1_BITS`, `TLB_L2_BITS`, `TLB_MAX_WIN` (page-table geometry) — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- `tlb_pte_t`, `tlb_l2_table_t` (PTE and L2 table types) — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`

*Explanation: One flat array covering every 4 KB page would need 65,536 8-byte entries, or 512 KB — too much SRAM. The design instead uses a hierarchical page table so only touched regions allocate lower-level tables.*

- **L1 Directory (`1 KB` per address space):** 256 pointers, each representing
  a 1 MB chunk.

*Codebase involved:*

- `tlb_space_t.l1[TLB_L1_ENTRIES]` in `tlb_smmu.h`
- L1 lookup inside `tlb_core.c`

*Explanation: Each process has a small top-level directory of 256 pointers. Each entry covers a 1 MB slice of the address space (256 pages × 4 KB).*

- **L2 Page Tables (`2 KB` each, 256 PTEs):** allocated **lazily on first
  touch** from a shared pool of 256 L2 tables (`512 KB`) placed in external
  QSPI PSRAM (`0x11000000`). Result: **0 bytes of SRAM** spent on L2 tables,
  and a `192 MB` sparse `tlb_mmap()` completes in microseconds.

*Codebase involved:*

- `tlb_l2_table_t`, `tlb_space_t.l1_valid[]` — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- `TLB_MAX_L2_TABLES`, `l2_bitmap` (L2 pool state) — `tlb_smmu/src/tlb_internal.h` and `tlb_smmu/src/tlb_core.c`
- pool placement — `tests/rp2350-unix-lite/main.cpp`, `tlb_smmu/include/tlb_smmu/uos_smp.h`
- `tlb_mmap()` — `tlb_smmu/src/tlb_vma.c`

*Explanation: Each 1 MB region gets a 2 KB table of 256 page entries only when a page in that region is first used. Those L2 tables are carved out of a PSRAM pool, costing no SRAM, so mapping a huge sparse range is just bookkeeping and very fast.*

## 2.3 Per-Core 32-Entry ASID Software TLB & Zero-IPI Shootdown

Walking `L1 → L2` in PSRAM on every trapped access costs ~4 µs. Each CPU core
therefore keeps a **32-entry, 2-way set-associative Software TLB** (`16 sets ×
2 ways`) in zero-wait-state SRAM, tagged with **`(ASID, VPN)`**:

*Codebase involved:*

- `tlb_entry_t`, `tlb_set_t` (TLB entry/set types) — `tlb_smmu/src/tlb_internal.h`
- `TLB_SETS` = 16, `TLB_WAYS` = 2 — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- `tlb_lookup_l()`, `tlb_insert_l()` — `tlb_smmu/src/tlb_core.c`
- `tlb_set_index()`, `tlb_make_tag()` — `tlb_smmu/src/tlb_internal.h`

*Explanation: Walking the page tables through PSRAM for every trapped access would be slow. So each core keeps a small translation cache in fast SRAM with 16 sets of 2 entries; each tag combines a process ID (ASID) and virtual page number (VPN).*

- **No TLB flush on context switch:** because each process carries a unique
  16-bit ASID, µOS++ IIIe SMP thread switches leave both cores' TLBs intact.

*Codebase involved:*

- `tlb_space_t.asid` — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- `G.next_asid` — `tlb_smmu/src/tlb_core.c`
- `tlb_port_current_space()` — `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `tlb_smmu/src/ports/rp2350_uos_smp_rv.cpp`

*Explanation: Each process/address space has a unique 16-bit ASID (1–65535; 0 is reserved for global kernel/SHM pages), and every soft-TLB entry stores it together with the virtual page number as `tag = (ASID << 16) | VPN`. When µOS++ IIIe SMP switches a CPU from thread A to thread B, the kernel simply runs under thread B’s address space (`tlb_port_current_space()` returns its ASID); it does not wipe or rewrite the TLB. Any cached entry belonging to A still sits in SRAM, but a lookup for B computes a different tag/set, so A’s entry is ignored and cannot be used by B. No flush loop and no cross-core IPI are needed on every thread switch, and if A runs again later its translations are still cached. Safety is preserved separately: when a page is unmapped/evicted/protected, `tlb_shootdown_page_l()` clears the exact `(ASID, VPN)` entry in both cores’ TLBs, and when an address space is destroyed `tlb_space_destroy()` unmaps it and calls `tlb_flush_asid_l()` so that freed ASID can be reused safely; global ASID-0 pages are handled by scanning all sets because they can be cached under any lookup ASID.*

- **Zero-IPI cross-core shootdown:** all page-table mutations (`tlb_munmap`,
  `tlb_mprotect`, Clock-LRU eviction) hold RP2350 hardware **SIO spinlock 31**.
  Because both cores' Software TLBs live in shared SRAM, the mutating core
  clears stale entries in **both** Core 0 and Core 1 TLBs directly — no
  inter-processor interrupts required.

*Codebase involved:*

- `tlb_port_lock()`, `tlb_port_unlock()` (SIO lock 31) — `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp`, `tlb_smmu/include/tlb_smmu/port.h`
- `tlb_shootdown_page_l()`, `tlb_flush_asid_l()` — `tlb_smmu/src/tlb_core.c`
- `tlb_munmap()`, `tlb_mprotect()` — `tlb_smmu/src/tlb_vma.c`

*Explanation: When one core changes page tables or evicts a page, it takes a shared hardware spinlock and directly invalidates matching TLB entries in both cores’ SRAM arrays, since both arrays are visible in shared memory. That avoids sending IPIs to tell the other core to flush.*

## 2.4 Three-Tier Physical Memory Hierarchy

| Tier | Physical Medium | Capacity | Role & Throughput |
|---------------|--------------------|-----------------|------------------------------------------------|
| **Tier 1 (Hot)** | Internal SRAM | the SRAM arena's frames the pool leaves: 384 KB (96 × 4 KB) idle on ARM, 340 KB (85) on RISC-V at current `code_arena_kb = 512` (388 KB / 97 and 344 KB / 86 with arena off), at least 64 KB | Resident active pages, Clock-LRU eviction |
| **Tier 2 (Fast Swap)** | Uncached QSPI PSRAM | **`5.0 MiB`** ARM / **`6.0 MiB`** RISC-V at current `code_arena_kb = 512` (**`5.5 / 6.5 MiB`** baseline with arena off; 32 KiB top bitmap leaves 1,400 / 1,656 usable 4 KB slots at that baseline) | Auto-tuned **125.0 MHz** QMI (`CLKDIV=2`, centered `RXDELAY`, 64 KB DMA-verified at boot) + **RP2350 32-bit DMA CH0**: **56.3 MB/s wr (`71 µs`) / 44.9 MB/s rd (`89 µs`)** on ARM; **54.1 / 43.5 MB/s** on RISC-V |
| **Tier 3 (Cold Swap)** | microSD MBR Partition 2 (`0x82`) | **`1 GB`** (`262,080` slots) | Automatic spill when working sets exceed the PSRAM tier; **SPI1 @ 41.66 MHz** default (**3.44 MB/s rd / ~2.0–2.5 MB/s wr**), or opt-in **PIO0 4-bit SDIO @ 41.66 MHz** (**4.93 MB/s rd / 2.7 MB/s wr**) |

*Codebase involved:*

- `frames_kb` (128 KB) — `os_config.json` → `FRAMES_KB` in `gen/os_config.h`, used by `tests/rp2350-unix-lite/main.cpp`
- `tlb_frame_meta_t`, `frames[]`, `clock_hand` — `tlb_smmu/src/tlb_internal.h`
- `frame_alloc_l()` and Clock-LRU logic — `tlb_smmu/src/tlb_core.c`

*Explanation: The fastest tier is the internal SRAM the process pool leaves free, in 4 KB page frames (97 when idle on the ARM root, at least 16). Resident pages live here, and when full, a clock-style LRU algorithm chooses a victim to move out.*

*Codebase involved:*

- `backend_memory.c` (QMI tuning, DMA CH0 setup/copy, `dma_ensure_init`, memory backend)
- `backend_tiered.c`
- swap slot layout and fast-tier count in `tlb_core.c`/`uos_smp.h`
- boot tuning in `tests/rp2350-unix-lite/main.cpp` and platform code

*Explanation: The second tier is part of the external PSRAM used as swap space: nominal 5.5 MiB on the ARM root (1 MB more is the apps' heap area; 1,400 usable 4 KB slots after the top bitmap), 6.5 MiB on the RISC-V root (1,656 usable slots). These numbers assume `code_arena_kb = 0` (arena off); a nonzero opt-in code arena plus its reserved 4 KB PSRAM staging slot/16 B-per-page metadata is inserted before swap and reduces it (active page-in staging is a 4 KB SRAM buffer). The QSPI controller is tuned at boot to run PSRAM at 125 MHz, and DMA channel 0 moves 4 KB pages between SRAM and PSRAM without CPU copy loops.*

*Codebase involved:*

- `backend_sdcard.cpp` (SPI1 driver, MBR scan, block read/write)
- `backend_sdio_pio.cpp` (PIO0 4-bit SDIO, CRC16, CMD handling)
- `backend_tiered.c`
- `tlb_smmu/include/tlb_smmu/uos_smp.h` (`TLB_SWAP_*` configuration)

*Explanation: The third tier is a raw Linux-swap-type partition on the SD card, giving 1 GB of cold page slots. Pages spill here only when the PSRAM tier is full. The default driver uses hardware SPI1; an optional PIO-driven 4-bit SDIO driver is faster but opt-in.*

`swap_alloc_l()` always fills the PSRAM part of the bitmap first (`__builtin_ctz`) and
spills to microSD only when it is full. Workloads that fit it (nominal 5.0/6.0 MiB regions at current `code_arena_kb = 512`; 5.5/6.5 MiB with arena off) run with **zero microSD
wear**. These PSRAM sizes are the arena-off baseline with `code_arena_kb = 0`; in the
current tree (`code_arena_kb = 512`) the swap is 5.0 / 6.0 MB and the shared
SRAM arena is 384 KB/96 frames ARM and 340 KB/85 frames RISC-V. When
`code_arena_kb > 0`, the executable code arena plus a reserved 4 KB PSRAM
staging slot and 16-byte-per-page `code_page_t` metadata (`CODE_ARENA_META_KB`)
are inserted after the heap/library area, shifting `TLB_PSRAM_SWAP_OFF` and
reducing nominal swap (active page-in staging is a 4 KB SRAM buffer; enabling
the arena also shrinks the shared SRAM arena by 4 KB). `PSRAM_SWAP_MB_STR` is generated from `TLB_PSRAM_SWAP_OFF` by
`cmake/os-config.cmake`.

*Codebase involved:*

- `swap_alloc_l()` and `swap_free_l()` in `tlb_core.c` (PSRAM fast range then circular `swap_hand` across SD slots)
- bitmap state in the port/init code

*Explanation: Swap-slot allocation scans the fast PSRAM bitmap for a free bit first and only uses SD slots if all PSRAM slots are occupied (1,400 on ARM, 1,656 on RISC-V after the 32 KiB bitmap at the top of PSRAM). Therefore workloads that fit the PSRAM tier never write swap pages to the card.*

## 2.5 Kernel C++ Virtual Memory & POSIX Virtual-Memory API

- **Linker-placed globals (`TLB_VRAM_BSS` / `TLB_VRAM_DATA`):** linker scripts
  define a `VRAM` region (`0x60000000`, `256M`, `NOLOAD` for `.vram_bss`),
  allowing multi-megabyte C/C++ arrays (e.g. `static float A[2000][2000]`)
  without overflowing Flash or SRAM.

*Codebase involved:*

- `.vram_data`, `.vram_bss (NOLOAD) > VRAM` — `tests/rp2350-unix-lite/unix.ld`, `tests/rp2350-unix-mixt/root-rv/unix_rv.ld`
- linker symbols `__vram_bss_start__`, `__vram_bss_end__` — same linker scripts
- `tlb_uos_smp_init()` boot registration — `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp`
- `TLB_VRAM_BSS`, `TLB_VRAM_DATA` macros — `tlb_smmu/include/tlb_smmu/uos_smp.h` / app-linker headers

*Explanation: C++ global arrays can be placed in the virtual-memory window through special linker sections instead of Flash or SRAM. The `NOLOAD` `.vram_bss` section means the binary does not contain megabytes of zero bytes; the OS registers the range as demand-zero virtual memory at boot.*

- **Transparent `new[]` / `delete[]`:** a hybrid µOS++ `pmr::memory_resource`
  routes small allocations (`< 8 KB`) to SRAM and large allocations (`>= 8 KB`)
  to `tlb_vmalloc_global()` with automatic trailing 4 KB guard pages.

*Codebase involved:*

- port implementations `rp2350_uos_smp.cpp`
- `rp2350_uos_smp_rv.cpp` (hybrid `pmr::memory_resource`/`new` hooks)
- `tlb_vmalloc`/`tlb_vmalloc_global` in `tlb_vma.c` and declarations in `posix.h`

*Explanation: C++ heap allocations are intercepted so small objects stay in the normal SRAM heap, while large blocks are allocated from virtual memory with a 4 KB guard page after them to catch overruns.*

- **POSIX VM & Shared Memory IPC (`tlb_smmu/include/tlb_smmu/posix.h`):** `tlb_mmap`,
  `tlb_munmap`, `tlb_mprotect`, `tlb_msync`, `tlb_madvise`, `tlb_vmalloc`,
  `tlb_vfree`, plus **named shared memory** (`tlb_shm_open`/`close`/`unlink`)
  in the global ASID-0 window `0x6FF00000`–`0x6FFFFFFF` (1 MB) visible at the
  exact same virtual address to all Arm and RISC-V apps. The 15 MB below it
  (`0x6F000000`–`0x6FEFFFFF`) is reserved for globally shared fixed-VA
  library data mapped privately per process (Section 6.6).

*Codebase involved:*

- `tlb_smmu/include/tlb_smmu/posix.h`
- implementations in `tlb_smmu/src/tlb_vma.c` and `tlb_smmu/src/tlb_shm.c`
- backend interface `include/tlb_smmu/backend.h`
- syscall wrappers in `unix_abi.h` and `main.cpp`

*Explanation: The library exposes Linux-like memory APIs for mapping ranges, changing protection, syncing, advising, and allocating virtual memory. Named shared-memory segments live in a special global 1 MB region, so processes on either ISA map the same virtual address to the same physical frames. The 15 MB immediately below it is reserved for the fixed virtual data addresses of `.unix_share` shared libraries; each process maps those pages privately copy-on-write.*

*Codebase involved:*

- `tlb_smmu/include/tlb_smmu/posix.h` (`TLB_LIB_FIXED_BASE/SIZE/END`, `TLB_MAP_LIB`)
- `tlb_smmu/src/tlb_vma.c` (`find_free_va_l`, `tlb_mmap_in` overlap guard)
- `tests/rp2350-unix-lite/main.cpp` (`share_map_process`, `share_va_alloc`)

## 2.6 Mechanics & Operation Diagram (With a Real Worked Example)

Every virtual address inside `0x60000000`–`0x6FFFFFFF` splits cleanly into an
8-bit L1 index, an 8-bit L2 index, and a 12-bit byte offset inside a 4 KB page:

*Codebase involved:*

- address splitting in `tlb_core.c`/`tlb_emulate.c`
- geometry constants in `tlb_smmu.h` (`TLB_PAGE_SHIFT 12`, `TLB_L1_BITS 8`, `TLB_L2_BITS 8`)

*Explanation: Relative to the window base, a virtual address has 16 page-number bits: the top 8 select the L1 directory entry, the next 8 select the PTE inside the L2 table, and the low 12 bits select a byte within the 4 KB page.*

![The 32-bit virtual address: L1 index, L2 index, page offset](figures/va-bits.svg){width=100%}

*Codebase involved:*

- `tlb_port_current_space()` — `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp`
- `shm_region_base_l()` — `tlb_smmu/src/tlb_shm.c`
- `tlb_lookup_l()` (`lookup_asid` vs `owner_asid`) — `tlb_smmu/src/tlb_core.c`

*Explanation: The bottom 255 MB of the window belongs to whichever private process is running, identified by its ASID. The top 1 MB belongs to the global shared-memory space with ASID 0.*

End-to-end operation from hardware trap through Soft-TLB, 2-level walk,
Clock-LRU eviction, zero-IPI shootdown, and 3-tier swapping:

![One VRAM access: trap, Soft-TLB, page walk, eviction, swap](figures/trap-flow.svg){width=85%}

*Codebase involved:*

- `tlb_mpu.c`
- `tlb_pmp_rv.c`
- `tlb_fault_m33.S`
- `arm_sup/arm_sup.c` and `rv_sup/rv_sup.c` (RPC bridge via `guest_bridge.h`/`rv_bridge.h`)
- host proxy in `main.cpp`

*Explanation: A floating-point load from the virtual window triggers the protection tripwire before memory is touched. If the code is running as a guest on switched Core 1, the guest supervisor forwards the fault details through a shared mailbox at `0x2007F000` to the host core.*

*Codebase involved:*

- `tlb_emulate.c` / `tlb_emulate_rv.c` decode helpers
- `tlb_emulate.c` (`tlb_fault_dispatch`)
- `tlb_port_lock()` / `tlb_port_unlock()` in `tlb_smmu/src/ports/rp2350_uos_smp.cpp` and `rp2350_uos_smp_rv.cpp` (lock 31), declared in `tlb_smmu/include/tlb_smmu/port.h`

*Explanation: The handler decodes the instruction to find the address, access width, and operation, determines which process/core is active, and acquires the global SIO spinlock that protects page-table/TLB state across both cores.*

*Codebase involved:*

- `tlb_set_index()` and `tlb_make_tag()` in `tlb_internal.h`
- `tlb_lookup_l()` in `tlb_core.c`
- TLB statistics in `tlb_state_t.st`

*Explanation: The handler hashes ASID+VPN to one of 16 sets and compares the full tag against the two cached ways. On a hit, it immediately knows the backing physical SRAM frame and its protection with no PSRAM page walk.*

*Codebase involved:*

- page walk (`tlb_pte_get_l`, from `tlb_touch_l`) — `tlb_smmu/src/tlb_core.c`
- `tlb_space_t`, `tlb_l2_table_t`, `tlb_pte_t` — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- L2 pool allocation (`l2_bitmap`) — `tlb_smmu/src/tlb_core.c`

*Explanation: On a TLB miss, the handler indexes the process’s L1 directory, finds (or lazily creates) the L2 table, and reads the PTE that says whether the page is in SRAM, demand-zero/unmapped-but-valid, or swapped to a slot.*

*Codebase involved:*

- `frame_alloc_l()`, `frame_release_l()`, `swap_alloc_l()`, Clock-LRU loop, `tlb_shootdown_page_l()` — `tlb_smmu/src/tlb_core.c`
- write-page backend — `tlb_smmu/src/backends/backend_tiered.c` → `backend_memory.c` / `backend_sdcard.cpp`
- `TLB_PTE_DIRTY`, `TLB_PTE_ACCESSED` — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`

*Explanation: If no free frame exists, the clock algorithm scans frame reference bits and gives recently used pages a second chance until it finds a victim. It invalidates that victim in both cores’ TLBs directly and, if the page was modified, writes it to the first available PSRAM swap slot or spills to SD.*

*Codebase involved:*

- page population, `swap_alloc_l()` fast-slot threshold, `tlb_insert_l()` — `tlb_smmu/src/tlb_core.c`
- backend page reads (DMA / SD) — `tlb_smmu/src/backends/backend_memory.c`, `backend_sdcard.cpp`
- slot layout constants — `tlb_smmu/include/tlb_smmu/uos_smp.h`, `tlb_smmu/src/tlb_core.c`

*Explanation: The chosen frame is filled with zeros for a fresh anonymous page, or read back from PSRAM or SD depending on the swap slot number. Then the tag/frame/protection is inserted into the current core’s TLB.*

*Codebase involved:*

- emulation implementations in `tlb_emulate.c` and `tlb_emulate_rv.c`
- locking/unlocking and resume in `tlb_core.c` and `tlb_fault_m33.S`
- guest-side emulators in `arm_sup.c`/`rv_sup.c` for cross-ISA apps

*Explanation: The handler now performs the original memory operation against the real SRAM frame plus offset, including FPU or exclusive/atomic instructions, releases the spinlock, advances PC past the faulting instruction, and returns to user code as if nothing happened.*

**Real worked example (`mat-arm.elf`, `ASID = 3`, Core 0, `va = 0x60205028`):**

1. **Bit split:** `rel = 0x00205028` → `VPN = 0x0205` (page 517), `L1 = 2`,
   `L2 = 5`, `offset = 0x028` (byte 40), `tag = 0x00030205`,
   `set = (0x0205 ^ 0x0020 ^ 0x0003) & 0xF = 6`.

*Codebase involved:*

- address decode/hash helpers in `tlb_internal.h` (`tlb_make_tag`, `tlb_set_index`) and fault path in `tlb_core.c`
- matched to the solver in `tests/rp2350-unix-mixt/solver/mat_arm.c`

*Explanation: Subtracting the window base gives the relative address; shifting right by 12 gives VPN 0x205. Its high byte is L1 index 2, low byte is L2 index 5, byte offset is 0x28, the combined ASID/VPN tag is 0x00030205, and the hash selects TLB set 6.*

2. **Fast path (TLB hit, `~2.12 µs`):** `G.tlb[0][6]` matches `0x00030205` →
   SRAM frame #17 (`0x20017000`). The handler reads 4 bytes from
   `0x20017028` into `s0`, advances `PC += 4`, and returns with zero PSRAM or
   SD traffic.

*Codebase involved:*

- `tlb_lookup_l()` hit path and `tlb_emulate.c` (`vldr` handling)
- frame arena pointer from `s_sram` in `main.cpp` (the SRAM arena shared with the pool) / port frame registration
- `tlb_g` in `tlb_core.c`

*Explanation: If the tag is already in Core 0’s set 6, the handler finds the physical frame pointer directly, performs the 4-byte FPU load from SRAM, skips the instruction, and returns without touching slow memory.*

3. **Cold swap path (TLB miss + all available SRAM arena frames full):**
   - Page walk reads `space->l1[2]` (SRAM) → L2 table at `0x11001800` (PSRAM)
     → `pte[5]` = `SWAPPED(slot 412)` (`412 < 1,400`, ARM root → PSRAM `0x1541C000`).

*Codebase involved:*

- page-walk path — `tlb_smmu/src/tlb_core.c`
- `TLB_PTE_SWAPPED`, `pte->backing` — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`, `tlb_smmu/src/tlb_core.c`
- PSRAM base/offset mapping — `tlb_smmu/src/backends/backend_memory.c`, `tlb_smmu/include/tlb_smmu/uos_smp.h`

*Explanation: With a miss and no free frames, the handler walks to the L2 table in PSRAM and sees the page is swapped to slot 412, which lies in the PSRAM fast tier at computed offset 0x1531C000.*

   - Clock-LRU picks dirty victim frame #17 (`0x20017000`, `VPN = 0x0014`),
     shoots down `0x00030014` in both Core 0 and Core 1 TLBs, allocates free
     fast-tier PSRAM slot #519 (`0x15387000`), and **DMA CH0** writes 4 KB at
     125 MHz in **`71 µs`** (or spills to microSD Partition 2 slot `>= 1,400`
     if more than 5.5 MB is swapped out).

*Codebase involved:*

- Clock-LRU + `tlb_shootdown_page_l()` + `swap_alloc_l()` in `tlb_core.c`
- DMA write in `backend_memory.c`
- PTE flags in `tlb_smmu.h`

*Explanation: A modified victim page is chosen, removed from both cores’ TLBs, given a free PSRAM swap slot, and copied out by DMA. The page’s PTE is updated to say it now lives in that swap slot.*

   - **DMA CH0** reads slot #412 (`0x1531C000 → 0x20017000`) in **`89 µs`**,
     marks `pte[5]` resident, inserts `0x00030205` into `G.tlb[0][6]`, loads
     `s0` from `0x20017028`, and resumes (`~160 µs` total vs `~3.3 ms` on SD).

*Codebase involved:*

- page-in path, `tlb_insert_l()` — `tlb_smmu/src/tlb_core.c`
- DMA page read — `tlb_smmu/src/backends/backend_memory.c`
- emulation/resume — `tlb_smmu/src/tlb_emulate.c`

*Explanation: The requested page is read from PSRAM into the freed frame, its PTE is marked resident, the new translation is cached in the TLB, and the original instruction is completed. PSRAM makes this roughly twenty times faster than SD swap.*

   - When `mat-arm.elf` calls `sys_vread (TILE (k, k), C, sizeof (tile_t))` for a tile at `0x60205000`, this
     lookup runs **once** for the whole 2,500-byte tile instead of 625 traps.

*Codebase involved:*

- `unix_api_t.vread`/`vwrite` in `unix_abi.h`
- implementations/syscall dispatch in `main.cpp` (and guest proxies in `arm_sup.c`/`rv_sup.c`)
- used by `mat_arm.c` and `mat_rv.c`

*Explanation: Bulk-copy syscalls resolve a page once and copy many bytes in one operation, avoiding a separate fault/emulation for every individual float or word.*

## 2.7 How the 1 GB microSD Swap Works

When total swapped-out memory exceeds the PSRAM fast tier (for example
during `vtest` 16 MiB or `vmem-arm.elf` 16 MB), `libtlb_smmu` seamlessly spills
cold 4 KB pages onto a dedicated raw partition on the onboard microSD card:

*Codebase involved:*

- `backend_tiered.c`
- `tlb_core.c` swap allocation
- `tests/rp2350-unix-lite/apps/vmem.c`/`apps_rv/vmem_rv.c`
- self-test `vtest` in `main.cpp`

*Explanation: If evicted pages exceed the PSRAM swap capacity, the allocator continues into a raw SD-card partition. The app does not need special code; the tiered backend simply uses SD for additional slots.*

![The microSD card: FAT32 partition, raw swap partition, the swap slots](figures/sd-layout.svg){width=100%}

*Codebase involved:*

- `backend_sdcard.cpp` and `backend_sdio_pio.cpp` (MBR read/scan for type `0x82`)
- `tests/rp2350-unix-lite/fat32.cpp` (Partition 1)
- `scripts/format-sdcard.sh` (card formatting helper)

*Explanation: The card layout has a normal FAT32 partition for apps/files and a separate raw swap partition. The swap driver discovers the second partition from the MBR partition table rather than using a filesystem.*

*Codebase involved:*

- swap bitmap/allocator in `tlb_core.c` and port init
- partition base (`swap_lba` found at probe, `base_lba` in the backend context) in `backend_sdcard.cpp`/`backend_sdio_pio.cpp`
- constants in `tlb_smmu.h` (`TLB_MAX_SWAP_SLOTS`) and `uos_smp.h`

*Explanation: One bitmap tracks free/used status for both tiers. Low slot numbers map to PSRAM; high slot numbers convert to a byte offset inside SD Partition 2, and dividing by 512 gives the starting sector; each 4 KB page spans eight 512-byte sectors.*

**How it operates step by step:**

1. **Zero-FS-corruption MBR discovery at boot (`backend_sdcard.cpp`):** the
   driver reads Sector 0 (MBR), checks `0x55AA`, and scans the four primary
   entries for Linux swap (`type == 0x82`, `>= 16 MiB`). It locks onto
   that partition's first sector (`swap_lba`, then `base_lba` of the
   backend; capped at `1,024 MiB`), leaving Partition 1 (`FAT32`, mounted
   by `fat32.cpp`) completely untouched by paging traffic.

*Codebase involved:*

- `tlb_sd_init` (it reads the MBR) in `src/backends/backend_sdcard.cpp` (and mirrored in `backend_sdio_pio.cpp`)
- `fat32.cpp`/`fat32.h` for Partition 1
- `include/tlb_smmu/backend.h` (`tlb_sd_info_t`)

*Explanation: At startup the SD driver reads the MBR signature and partition entries, finds the swap-type partition big enough to use, and records its starting LBA. Swap reads/writes only touch that raw partition, so the FAT32 filesystem remains intact.*

2. **Unified swap bitmap (`g_swap_bitmap`, 32 KB for 1 GB, at the top of PSRAM, sized from the swap found at boot):** tracks all
   `262,144` × 4 KB slots (`1 bit/slot`). On every dirty eviction,
   `swap_alloc_l()` always checks PSRAM slots `0..1,399` first (ARM; `0..1,655` on RISC-V) via
   `__builtin_ctz`. Only when the PSRAM tier is full does a **circular
   rover** (`G.swap_hand`) allocate across the SD slots after it (to `262,143`), spreading
   writes evenly across the partition on top of the card's internal FTL.

*Codebase involved:*

- `swap_alloc_l()`, `swap_free_l()` — `tlb_smmu/src/tlb_core.c`
- `g_swap_bitmap` storage/initialization — platform/SMP ports (`tlb_smmu/src/ports/rp2350_uos_smp*.cpp`)
- swap configuration — `tlb_smmu/include/tlb_smmu/uos_smp.h`

*Explanation: The 32 KB bitmap has one bit per 4 KB slot across the full 1 GB. The allocator searches the bit array for the first zero bit using the CPU’s count-trailing-zeros instruction; PSRAM bits come first. Only when those bits are exhausted does it walk a rotating pointer through SD slots to avoid repeatedly hitting the same area.*

3. **One multi-block transfer per 4 KB page:** each 4 KB page equals exactly
   **8 consecutive 512-byte sectors** (`LBA = base_lba + (soff >> 9)`),
   transferred in a single SD transaction:

*Codebase involved:*

- `backend_sdcard.cpp` (CMD18/CMD12 read, CMD25 write, SPI FIFO loop)
- `backend_sdio_pio.cpp` (PIO0 SM0/SM1, 4-lane CRC16, CMD18/CMD25)
- `backend_tiered.c` dispatch

*Explanation: Each swapped page maps to eight contiguous sectors and is read or written with SD multi-block commands in one transaction. The PIO SDIO path uses four data lines in parallel and is faster than the single-data-line SPI1 path.*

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
     the PSRAM tier.

*Codebase involved:*

- pin/SPI1 register setup in `backend_sdcard.cpp` (and PIO pins in `backend_sdio_pio.cpp`)
- LED toggling/GPIO config in `tests/rp2350-unix-lite/main.cpp`/platform code
- `main.cpp` SD statistics

*Explanation: SD traffic uses separate pins and the separate SPI1 controller, so it does not stall code executing from QSPI Flash (XIP). An LED toggles during SD transfers, giving a visual indicator of whether a workload has spilled beyond PSRAM into SD.*

4. **Immediate reclamation, reboot reset & one-time card setup:** when an app
   calls `munmap`/`vfree` or exits, `swap_free_l()` clears its bitmap bits in
   both tiers (`free` returns to `0 KB` used). On every reboot, `tlb_init()`
   zeroes the entire 32 KB swap bitmap (freeing all 1 GB instantly) and
   `tlb_sd_clean_swap()` scrubs the first and last 64 KB of Partition 2
   without touching Partition 1 (FAT32). To prepare a blank card once on Linux:

```sh
sudo scripts/format-sdcard.sh /dev/sdX 1024
```

*Codebase involved:*

- `tlb_shm.c`/`tlb_vma.c`/`tlb_core.c` unmap and free paths calling `swap_free_l()`
- `tlb_init()` and `tlb_sd_clean_swap()` in the ports/SMP init and `backend_sdcard.cpp`/`backend_sdio_pio.cpp`
- script `scripts/format-sdcard.sh`

*Explanation: Freeing virtual memory releases its swap slots immediately in the bitmap. At boot the bitmap is cleared so all 1 GB is considered free, and the driver zeroes a small head/tail area of the raw swap partition as a sanity scrub without disturbing FAT32. The shell script creates the two-partition MBR on a new card.*

## 2.8 Executable Code Treatment: Code-VMEM, Paged Apps and Overlays

Until this branch, executable code had two treatments: a normal app's code
was stream-linked into a Flash `FK_APP` extent and run XIP, or
`UNIX_CODE_IN_SRAM` loaded the whole app into one SRAM pool block. The new
code-treatment layer adds a third and fourth path — **Code-VMEM demand
paging** (`UNIX_CODE_PAGED`) and **Level-2A overlays**
(`UNIX_CODE_OVERLAY` + `.overlay_pages` + `sys_overlay_load()`) — while
leaving the normal cached and in-SRAM paths intact when the arena is off.

### 2.8.1 The four code placement paths

| Path | Code location and mechanism | Constraints / role |
|---|---|---|
| **Normal cached app** (default) | `exec` streams the relocatable ELF (and libraries) directly into a 12 MB Flash app-store extent (`FK_APP`, format `dyn-share-objhdr-v5`); code runs XIP, globals live in a persistent PSRAM `Cache Data` block or library window/fixed VA | full `.lib`/newlib support; bounded by the Flash app store and cache entry/Cache Data limits; no whole-file RAM staging |
| **`UNIX_CODE_IN_SRAM`** | the whole app (code, globals, heap, main stack) is loaded into one block of the SRAM process pool and never cached in Flash/PSRAM | SRAM speed for small/self-contained apps; no libraries; limited by one pool block |
| **`UNIX_CODE_PAGED`** | first `exec` stream-links page-separated code into a persistent Flash `FK_APP` extent and reserves a contiguous span in the 512 KB PSRAM executable arena; fixed `.rodata`/metadata pages stay resident/pinned, RX `.text` pages start as trap stubs and fault in from Flash → 4 KB SRAM staging → cached PSRAM arena | native or guest single-module app; whole span must fit the arena (128 pages at `code_arena_kb = 512`); page-separated layout required; no `.lib` imports yet |
| **Paged + Level-2A overlay** | the paged base app reserves `.overlay_pages` trailing pages; read-only `UNIX_CODE_OVERLAY` images are looked up/stream-linked into their own Flash `FK_APP` entries (`overlay = 1`) and remapped into that fixed window | base + one overlay must fit the span, while total logical code across any number of overlay files can exceed the arena; overlays are read-only self-contained code/rodata with no writable data or library imports |

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (`proc_spawn_inner`, `paged_flash_spawn`, `paged_start_cached`, `paged_load`, `paged_overlay_load`)
- `tests/rp2350-unix-lite/unix_abi.h` (`.unix_needs` v2, flags `UNIX_CODE_IN_SRAM`/`UNIX_CODE_PAGED`/`UNIX_CODE_OVERLAY`, `overlay_pages`, `unix_api_t.overlay_load`)
- `tests/rp2350-unix-mixt/paged/` (`paged.c`, `paged_main.c`, `overlay_main.c`, `overlay_a.c`, `overlay_b.c`, `app_elf_paged.ld`, `Makefile`)

*Explanation: The OS selects the treatment from the app's `.unix_needs` record. A normal app still gets the fastest general path through the streamed Flash cache; `UNIX_CODE_IN_SRAM` is the explicit whole-app SRAM fallback; a paged app trades a bounded executable PSRAM span for demand-loaded 4 KB code pages; and a paged app with `.overlay_pages` can swap read-only images in that span on explicit request. Direct `exec` of an overlay image is rejected because overlays are loaded by their parent app, not as standalone processes.*

### 2.8.2 Portable code-VMEM core and state machine

The portable core in `tlb_smmu/code_vmem.c` (public API in
`tlb_smmu/include/tlb_smmu/code_vmem.h`) owns no memory and contains no
RP2350 register access. It receives a fixed executable arena base and page
count, a descriptor array, a 4 KB staging buffer and four callbacks
(`read_page`, `install_page`, optional `verify_page`, optional
`can_evict`). Each page has a compact **16-byte `code_page_t`** carrying a
32-bit backing reference, 16-bit owner and span-page index, state, flags
(`PINNED`), wrap-aware 16-bit LRU timestamp, reserved byte and per-span ISA.
The state machine is `FREE → STUBBED → LOADING → RESIDENT`, with `FAULTED`
on a failed read/install/verify; allocation returns contiguous spans
(`code_vmem_alloc_span`, `_isa`, and `code_vmem_alloc_span_at_isa` for a
cached fixed `code_base`) and fills every page with the selected ISA's
repeat-trap halfword: ARM Thumb UDF `0xDE00` or RISC-V illegal `0x0000`.

On an instruction fetch, the architecture fault hook calls
`code_vmem_fault(vm, pc)`. The result is one of `CODE_FAULT_NOT_ARENA`
(outside the arena), `NOT_OWNED` (page is free/unowned), `REAL` (the page
is resident, so the instruction is a genuine app fault), `LOADED` (the page
was installed and the handler must retry the same PC), `FAULTED` (backing/
install/verify failed), `BUSY` (another core is currently loading it;
the handler retries) or `INVAL`. A successful load uses `read_page` into
the staging buffer, `install_page` (copy/cache clean-invalidate/barriers),
optional `verify_page`, and marks the page `RESIDENT` with a fresh LRU
generation. `mark_resident()` pins fixed `.rodata`/metadata pages without a
backing read; `set_pinned()`, `evict_page()`, `evict_lru()` and
`set_evict_limit()` implement LRU reclamation with wrap-safe generation
comparison and a `can_evict` policy hook; `crc32()` provides the
IEEE-802.3 nibble-table checksum used by page manifests. The host test
`tests/code-vmem/` (191 checks, 0 failed) covers allocator fragmentation/
reuse, trap-stub fill/fault transitions, duplicate faults, multi-app reuse,
fixed-base spans, reentrant BUSY, read/install/verify failures, pinning/LRU/
`can_evict`, overlay remapping/replacement/validation, mixed-ISA spans and
CRC known vectors.

*Codebase involved:*

- `tlb_smmu/code_vmem.c`, `tlb_smmu/include/tlb_smmu/code_vmem.h`
- `tests/code-vmem/test_code_vmem.c`, `tests/code-vmem/Makefile`

*Explanation: The core deliberately treats code like a tiny virtual-memory subsystem: pages are stateful descriptors in a bounded executable arena, a fault can allocate/load/verify a page and resume the same PC, and replacement is explicit and policy-checked. Because hardware registers and RTOS calls live only in the OS callbacks, the same logic is exhaustively testable on Linux and reused by both ARM and RISC-V roots/guests.*

### 2.8.3 Paged app lifecycle and Flash-backed persistence

The address-space layout is checked by `paged_elf_layout()`. A paged app
must be linked page-separated: every retained function starts on a 4 KB
boundary (built with `-O2 -ffunction-sections -falign-functions=4096` and
`app_elf_paged.ld` using `SUBALIGN(4096)` plus a kept `.rodata.paged_align`),
so no instruction crosses a page boundary. SCL's packed sections may mix
executable and fixed non-writable sections in any order; the loader builds
a per-page `fixed_map`, makes fixed `.rodata`/`.unix_needs`/exidx pages
resident and pinned, and treats executable-only pages as demand-paged RX.
A page shared by executable and fixed bytes is kept resident (safe, not
demand-paged). The linker output is a single module — libraries and
writable data in overlay images are rejected.

On the first `exec` with `code_arena_kb > 0`, `paged_flash_spawn()` opens
the app as a FAT `byte_source`, reads `.unix_needs` and layout, chooses a
free contiguous arena span, and stream-links the app with SCL patch 0007
(`measure_split_set_no_init` / `load_split_set_stream_no_init`) directly
into a new persistent `FK_APP` Flash extent. The extent stores linked page
images at `code_off`, the initial globals at `data_off`, and a persistent
**per-page CRC-32 manifest** at `page_crc_off` (`page_crc_count =
span_pages`); the header records `paged = 1`, `code_base`, `rx_pages`,
`span_pages`, `overlay_pages` (base app window), CRC offsets/count and
needs. Globals use a persistent PSRAM `Cache Data` block (`data_blk`/
`data_bytes_mem`). `flash_check()` validates all paged bounds and every
manifest CRC. A first run prints `paging NAME in flash (N pages, RX ...,
overlay-window pages, 1 KB globals)`; later runs reuse the entry and fixed
`code_base` span via `code_vmem_alloc_span_at_isa()` (or allocate a new
span/extent if that span is busy). If the Flash cache is unavailable the
older PSRAM-backed `paged_load()` fallback links/runs the same layout in
the app area.

Every Flash page-in checks the manifest CRC before installing the page;
the install path copies through the 4 KB SRAM `s_code_stage`, cleans/
invalidates the XIP/PSRAM cache lines and executes barriers, and
`code_vm_verify_page()` compares the installed bytes. A global code lock
serializes staging, installs, span allocation/free and eviction across both
cores. Resident RX pages can be reclaimed (`code limit N` or explicit
`code evict`) back to trap stubs and refilled on next fetch; fixed/pinned
pages and pages whose owner cannot be safely evicted are skipped. On exit
or kill, `elf_release()` releases the live arena span, backing token and
descriptors while leaving the Flash entry and `Cache Data` block cached for
later runs. `codetest`, `code info|stats|limit <n>|evict <pid> [page]|reset`,
`free` and `flash check` expose and verify all of this; stale entries from
another build/root/layout are dropped at boot.

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (`paged_elf_layout`, `paged_start_cached`, `paged_flash_spawn`, `paged_load`, `code_vm_read_page`, `code_vm_install_page`, `code_vm_verify_page`, `cmd_code`, `cmd_codetest`)
- `tests/rp2350-unix-lite/unix_abi.h`, `cmake/os-config.cmake`
- `tests/rp2350-unix-mixt/paged/app_elf_paged.ld`

*Explanation: The persistent Flash extent is the clean backing store for page images, so a paged app pays the streamed-link/write cost once per changed file/build and then executes from its cached arena pages. Page CRCs make corruption detectable on every refill and by `flash check`; fixed pages stay pinned, while reclaimable RX pages refill transparently from Flash and resume at the trapped instruction.*

### 2.8.4 Fault path, eviction policy and guest paging

On the ARM root, `tlb_mpu_install` enables `SHCSR.USGFAULTENA` and the
UsageFault hook `tlb_usagefault_hook` forwards the stacked PC to
`code_handle_fault_pc()`; on the RISC-V root the illegal-instruction hook
`tlb_code_fault_rv` in `tlb_emulate_rv.c` does the same for mcause 2/3.
`code_handle_fault_pc()` calls `code_vmem_fault()` under the code lock,
retries `BUSY` with a bounded loop, rejects `NOT_OWNED`/`FAULTED` as app
faults, treats `REAL` as an ordinary instruction fault, and advances/returns
so the faulting instruction retries after `LOADED`. A single arena can hold
both ARM and RISC-V spans because each span records its trap-stub ISA.

A guest app runs the same paged path on Core 1: its supervisor traps the
illegal instruction and sends `RV_RPC_CODE_FAULT` (mailbox opcode 30) to
Core 0's guest proxy, which services the page-in with the shared code
manager and returns success only when the page is installed; the supervisor
then retries the same PC. The code manager's `can_evict` callback refuses
to evict pages of an uncached/multi-threaded native app or a guest that is
not blocked in its fault RPC, so LRU never pulls a page out from under a
concurrently executing thread. The code arena is physical cached PSRAM
outside VRAM; the guest VRAM trap window stays non-executable. Native apps
remain privileged (no hardware W^X/per-app code isolation), matching the
existing protection model.

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (`code_handle_fault_pc`, `code_vm_can_evict`, `tlb_usagefault_hook`, `tlb_code_fault_rv`, guest proxy `RV_RPC_CODE_FAULT`)
- `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `tlb_smmu/src/tlb_emulate_rv.c`
- `tests/rp2350-unix-lite/rv_sup/rv_sup.c`, `tests/rp2350-unix-mixt/arm_sup/arm_sup.c`, `tests/rp2350-unix-mixt/shared/guest_bridge.h`
- `tlb_smmu/code_vmem.c`

*Explanation: The fault path distinguishes genuine app faults from demand-paging traps and handling contention. Guest faulting is proxied through the existing mailbox so Core 0 remains the single owner of page state, Flash access and cache maintenance; eviction policy prevents concurrent threads from losing the page they are executing.*

### 2.8.5 Level-2A overlays and the v2 app ABI

Level-2A overlays reuse the paged mechanism to support logical code larger
than the arena or modular read-only code sets. The app ABI version 2 is a
28-byte `unix_needs_t` record (`magic`, `version`, `stack`, `heap`,
`thread_stack`, `flags`, `overlay_pages`); version 1 remains accepted with
`overlay_pages = 0`. A paged base app specifies `.overlay_pages = N`, which
reserves the trailing N pages of its arena span as a fixed overlay window.
Overlay images are built with `.flags = UNIX_CODE_OVERLAY`, have no writable
`.data`/`.bss` and no `.lib` imports, and are linked at the parent's
overlay-window address (`overlay_entry` exported; `app_entry` accepted as
fallback).

At run time the app calls `sys_overlay_load("file.elf")` (libunix API; guest
RPC `RV_RPC_OVERLAY_LOAD = 31`). The OS validates the caller is paged with a
window, the overlay ISA/flags/layout, and that its span fits the window; it
looks up a cached overlay entry or stream-links a new one into its own
`FK_APP` extent (`paged = 1`, `overlay = 1`, same per-page CRC manifest),
then calls `code_vmem_remap_pages()` to stub/replace the window with the
new backing token, installs the overlay's fixed pages resident/pinned, and
returns the entry pointer. Switching releases the old overlay backing token;
old pointers into the window become invalid by design. Reloading the
currently active overlay returns the same entry without relinking or
duplicating the directory entry; overlay loads and shell Flash-store
mutations are serialized by a code-store mutex; the new extent is marked
active before fixed-page installation so eviction cannot drop it. A guest
overlay load that must write Flash parks in the supervisor RPC wait loop on
`sup_halt_req` so Core 0 can turn XIP off, write, and resume. The fixtures
`paged-overlay-arm/riscv` (5 base pages + 8-page window) with
`paged-ovl-a/b-arm/riscv` (8 pages each, 7 RX + 1 fixed) test A→B→A
switching and cached reload (`PAGED OVERLAY OK`); base + A + B = 21 logical
pages exceeds the 16-page no-PSRAM arena and demonstrates the same
switching/caching/CRC/RPC paths in the 128-page PSRAM arena.

*Codebase involved:*

- `tests/rp2350-unix-lite/unix_abi.h` (v2 `unix_needs_t`, `UNIX_CODE_OVERLAY`, `overlay_pages`, `sys_overlay_load` slot)
- `tests/rp2350-unix-lite/main.cpp` (`paged_overlay_load`, `code_vmem_remap_pages` call, `sup_halt_req` park, overlay store validation)
- `tests/rp2350-unix-mixt/paged/overlay_main.c`, `overlay_a.c`, `overlay_b.c`
- `tlb_smmu/code_vmem.c` (`code_vmem_remap_pages`)

*Explanation: Overlays are explicit rather than transparent: the app decides when to switch and gets back the new entry point, so no function-pointer tracking or automatic relocation is needed. Each overlay is cached as its own Flash object with CRC protection, while the parent's fixed window is remapped atomically under the code lock; this allows an unbounded set of read-only overlay files to share one bounded arena window.*

### 2.8.6 Configuration, diagnostics, tests and remaining limits

The checked-in `os_config.json` sets `code_arena_kb = 512` (128 pages;
`0` disables the code-VMEM runtime and `codetest`/`code` report disabled).
CMake derives `CODE_ARENA_BASE` (ARM `0x11280000`, RISC-V `0x11180000` at
the current layout), `CODE_ARENA_PAGES`, `CODE_ARENA_META_KB = 8 KB`
(reserved 4 KB PSRAM staging slot + 16 B/page descriptor block rounded to
4 KB), `CODE_ARENA_STAGING_BASE`, `CODE_ARENA_DESC_BASE` and shifts
`TLB_PSRAM_SWAP_OFF` / generated `PSRAM_SWAP_MB_STR`. The active page-in
staging buffer is the separate 4 KB SRAM `s_code_stage`, which reduces the
shared SRAM arena by 4 KB: current configuration gives 384 KB/96 frames
ARM and 340 KB/85 RISC-V, and PSRAM swap 5.0 MB ARM / 6.0 MB RISC-V
(arena-off baseline: 5.5/6.5 MB and 388/344 KB, 97/86 frames). The reserved
4 KB PSRAM staging slot in `CODE_ARENA_META_KB` is currently unused.

Diagnostics: `codetest` allocates a page, causes a fault/load, verifies
`loads`/`faults` and frees it (`page-in=OK value=42 loads=1 faults=1
free=OK`); `code info` shows arena base/pages/owner spans; `code stats`
shows faults/loads/failures/evictions/busy/timings; `code limit N` sets
the LRU resident limit; `code evict <pid> [page]` forces a page back to a
stub; `code reset` clears counters; `free` reports code arena used/resident/
stubbed/faulted and fault timing/eviction/failure counters; `flash check`
validates paged/overlay entries and every page CRC. On board with all ten
paged/overlay fixtures, both roots pass `mux.py --test` 19/19 and
`test-shell.py` 54/54; RISC-V `--all` boot self-test reports 351 pass / 0
fail / 4 skipped (ARM four-fixture run 348 / 0 / 1; arena-off RISC-V
321 / 0 / 4), including 18 LRU evictions observed during the self-test.
Measured page-in cost during board runs is roughly 1.4–1.5 ms average
(up to ~8–9 ms max) from Flash/PSRAM staging with CRC/install/cache
maintenance; resident code executes from cached PSRAM at full speed.

Remaining limits/future work: arbitrary-layout SCL page-aware loading
(beyond the explicit page-separated fixture layout), `.lib` modules inside
paged apps, PSRAM/SD code backing tiers beyond the Flash app-store extent,
hardware W^X/per-app code isolation for privileged native apps, and
reclaiming the unused 4 KB PSRAM staging slot. The current implementation
is complete for single-module page-separated `UNIX_CODE_PAGED` apps and
Level-2A overlays on both roots/guests; see `code-vmem-smmu.md` §11 for
the authoritative status list.

# 3. Dual-Root Heterogeneous SMP OS & POSIX-Style Shell

## 3.1 One Source File, Two Boots (`ARM Root` or `RISC-V Root`)

`tests/rp2350-unix-lite/main.cpp` compiles for either ISA (`__riscv`
selects `ROOT_RV = 1`):

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (`#if defined(__riscv) #define ROOT_RV 1`)
- `CMakeLists.txt`, `CMakePresets.json`
- `cmake/board-rp2350-arm.cmake`, `cmake/board-rp2350-riscv.cmake`

*Explanation: The same OS implementation file is compiled by either toolchain; the RISC-V compiler defines `__riscv`, which flips a macro so the correct architecture-specific code, register addresses, and guest-supervisor choice are compiled in.*

- **ARM root (`rp2350-arm:/# `):** 2× Cortex-M33 running µOS++ IIIe SMP from
  SRAM.

*Codebase involved:*

- `cmake/board-rp2350-arm.cmake` (µOS++ Cortex-M33 port + kernel `cortexm-pico2` board files)
- `tlb_smmu/src/ports/rp2350_uos_smp.cpp`
- `tests/rp2350-unix-lite/unix.ld` (hot library sections in RAM)
- `main.cpp` prompt `rp2350-arm:/# `

*Explanation: In the Arm boot, both Cortex-M33 cores run the µOS++ IIIe real-time kernel in symmetric multiprocessing mode, with the hot kernel/MMU code executing from internal SRAM.*

Arm apps (`.ELF`, `e_machine` = ARM) run natively as unpinned SMP threads
  across both cores (`AFF=0+1`).

*Codebase involved:*

- `main.cpp` (`proc_spawn`, `elf_load`: `e_machine` decides native or guest; process threads and affinity)
- `rp2350_uos_smp.cpp` SMP port
- apps in `tests/rp2350-unix-lite/apps/`

*Explanation: An ARM `.ELF` app executes directly on Cortex-M33 and can run on either core; µOS++ scheduling is not restricted to Core 0.*

Launching a RISC-V app takes Core 1 offline via
  `scheduler::cpu_online(1, false)`, loads the Hazard3 guest supervisor
  (`rv_sup.bin`, 5,796 B at `0x2007C000`; its C++ runtime runs from flash at
  `0x103F0000`), sets `ARCHSEL = 0x2`, resets Core 1, and
  serves its syscalls/VRAM traps through the shared `0x2007F000` mailbox.

*Codebase involved:*

- `main.cpp` (`ARCHSEL_NATIVE 0x0`, `ARCHSEL_GUEST 0x2`, `kOtpArchsel = 0x40120158`, Core 1 guest launch/proxy thread)
- `tests/rp2350-unix-lite/rv_sup/` (`rv_sup.bin`, `rv_sup.c`, `rv_entry.S`, `rv_bridge.h`)
- `shared/guest_bridge.h`
- linker reservations in `unix.ld`

*Explanation: For a RISC-V guest app on the Arm root, the OS removes Core 1 from the Arm scheduler, copies the small RISC-V supervisor into SRAM, tells the chip’s architecture-select register that Core 1 should next boot as Hazard3, resets Core 1, and then services its syscalls and memory faults via the shared RPC mailbox.*

When
  the last RISC-V app exits or is killed, Core 1 automatically switches back to
  Cortex-M33 SMP.

*Codebase involved:*

- guest-active bookkeeping (`g_core1_is_guest`, `g_guest_active_count`) and switch-back logic in `main.cpp`
- SMP core online/offline hooks in `rp2350_uos_smp.cpp`

*Explanation: Once no RISC-V guest tasks remain, the OS clears core-1 guest mode, restores ARCHSEL to native Arm, resets Core 1 back into the Arm supervisor/kernel path, and brings Core 1 back into µOS++ SMP.*

- **RISC-V root (`rp2350-riscv:/# `):** 2× Hazard3 RV32 running µOS++ IIIe SMP
  from XIP Flash.

*Codebase involved:*

- `cmake/board-rp2350-riscv.cmake` (µOS++ RISC-V port + kernel `riscv-pico2` board files)
- `root-rv/unix_rv.ld` (FLASH text/XIP, RAM `.psram_ram` and hot libtlb_smmu objects (`*/tlb_smmu/src/*`))
- port `rp2350_uos_smp_rv.cpp`
- `main.cpp`

*Explanation: In the RISC-V boot, both Hazard3 cores run the RISC-V µOS++ SMP kernel, with the main code executing in place from QSPI Flash (XIP) while hot library code is copied to SRAM.*

RISC-V apps run natively on both cores; Arm apps hot-switch
  Core 1 to Cortex-M33 via the `arm_sup.bin` supervisor (`0x2007A000`, 20 KB with the C++ runtime of ARM guests;
  `ARCHSEL = 0x1`) and switch back automatically when done.

*Codebase involved:*

- `main.cpp` (`ARCHSEL_NATIVE 0x3`, `ARCHSEL_GUEST 0x1`, Arm guest setup)
- `tests/rp2350-unix-mixt/arm_sup/arm_entry.S`
- `arm_sup.c`
- `arm_sup.ld`
- `shared/guest_bridge.h`
- `root-rv/unix_rv.ld` (0x2007A000 supervisor + 0x2007F000 mailbox reservation)

*Explanation: Native RISC-V apps use both Hazard3 cores. An Arm app causes Core 1 to be taken offline, the Arm Cortex-M33 supervisor is loaded into top SRAM, ARCHSEL is set so Core 1 boots as Arm, and its MemManage/syscall traffic is proxied to Core 0. Afterwards Core 1 returns to RISC-V.*

- **Zero thread pinning:** no user or kernel thread is ever pinned to Core 0;
  µOS++ wake placement dispatches woken threads to idle peer cores via IPI.

*Codebase involved:*

- µOS++ IIIe SMP integration in `tlb_smmu/src/ports/rp2350_uos_smp.cpp`
- `rp2350_uos_smp_rv.cpp`
- include `tlb_smmu/include/tlb_smmu/uos_smp.h`
- build flag `OS_USE_SMP_SCHEDULER=1` in `CMakeLists.txt`

*Explanation: Threads have affinity for either core, not a fixed core. When a thread wakes, the scheduler can select an idle peer core and notify it with an inter-processor interrupt so both cores stay utilized.*

## 3.2 Interactive Shell Commands

The shell provides full line editing (arrow keys, Home/End, Delete, 16-entry
history, `Ctrl-C`, `Ctrl-L`) and non-blocking multitasking for many
concurrent processes (OS-decided admission up to `MAX_PROC_SLOTS = 16`;
`max_procs` is an optional cap, default 0):

The process pool now admits apps dynamically up to `MAX_PROC_SLOTS = 16` (`max_procs = 0` default);
OS-decided dynamic process admission is implemented in `code-vmem-smmu.md`
§3.1.3.1/§11; the `s_procs[16]` pointer table is the trap-safe index and
descriptors are allocated from the SRAM pool.

*Codebase involved:*

- shell implementation in `tests/rp2350-unix-lite/main.cpp` (`kMaxProcs`, the process table and SRAM pool, line-editor/parser)
- terminal scripts under `rp2350-unix-mixt/`

*Explanation: The shell reads/edit commands interactively with history and control keys, and it can keep many processes active simultaneously without blocking the prompt on one app. Admission is OS-decided at run time up to `MAX_PROC_SLOTS = 16` (descriptors from the SRAM pool, runtime library windows, dynamic guest tasks; `max_procs = 0` default).*

| Group | Commands | Purpose |
|------------------|----------------------------------|------------------------------------------------|
| Files (FAT32 Part 1) | `ls`, `cat <f>`, `write <f> <txt>`, `rm <f>` | Inspect and edit files on the SD card |
| Host file transfer | `rx <f> <sz>`, `tx <f>` | CRC32-checked UART0 upload/download (`xfer.py`) |
| Process control | `exec <app> [args]`, `spawn <a1..a6>`, `ps`, `kill <id\|name\|all>`, `wait` | Launch any mix of ARM + RV32 `.ELF` apps; prompt returns immediately |
| Memory & IPC | `free`, `shm [rm\|clear]`, `vtest`, `codetest` (code-arena probe when `code_arena_kb > 0`), `sdbench`, `flash [ls\|test\|check\|put <f> [name]\|rm <name>\|clear\|evtest\|pctest]`, `lib [ls\|rm <name.lib>]`, `bench <app> [runs]` | Live SRAM/PSRAM/SD/TLB counters, SHM segments, 16 MiB `new[]` test, 256 KB SD + PSRAM DMA benchmark, the flash app store (code cache, data files) |
| Code treatment | `codetest`, `code [info\|stats\|limit <n>\|evict <pid> [page]\|reset]`, `flash check` | Probe arena alloc/page-in/free, show spans/page states/evictions/timings, set LRU resident limit, evict a page, reset code stats, verify paged/overlay CRC manifests (`code-vmem-smmu.md` §11) |
| System & terminals | `uname`, `arch`, `echo <txt>`, `mux [on\|off]`, `help`, `exit` | Root ISA/clocks, live `ARCHSEL_STATUS` & switch count, framed mux mode |

*Codebase involved:*

- `tests/rp2350-unix-lite/fat32.cpp`/`fat32.h` (FAT32 directory/file APIs)
- shell command handlers in `main.cpp`

*Explanation: These shell commands list, display, create/overwrite, and delete files inside the FAT32 filesystem on SD Partition 1.*

*Codebase involved:*

- shell handlers in `main.cpp` (rx/tx protocol and CRC32)
- host tools `tests/rp2350-unix-mixt/xfer.py` and `shell.sh --push/--pull`

*Explanation: `rx` receives a file from the host over UART with a size and CRC check; `tx` sends a board file back to the host. In practice the host tools wrap these commands.*

*Codebase involved:*

- process launcher/guest dispatch in `main.cpp` (`proc_slot_t`, `kMaxProcs`, native/guest runners)
- shared syscall ABI `unix_abi.h`
- `fat32.cpp` loader

*Explanation: These launch one or several `.ELF` apps (any mix of Arm and RISC-V; `exec` passes `argc` / `argv`), list running processes, terminate them cleanly, or wait for completion. `spawn` can start up to four at once.*

*Codebase involved:*

- statistics and command handlers in `main.cpp` (`tlb_stats_t` in `tlb_smmu.h`)
- SHM API `tlb_smmu/src/tlb_shm.c` and `posix.h`
- backend benchmarks in `backend_memory.c`/`backend_sdcard.cpp`/`backend_sdio_pio.cpp`

*Explanation: These show SRAM/PSRAM/SD/TLB usage, list or delete named shared-memory segments, run a 16 MiB virtual-memory stress test, and benchmark SD plus PSRAM DMA throughput. When `code_arena_kb > 0`, `codetest` also exercises a code-arena page-in; otherwise it prints a disabled message.*

*Codebase involved:*

- shell handlers in `main.cpp`
- `g_mux_mode` and framing code
- `shell.sh`
- `mux.py`
- `term.py`

*Explanation: These report OS/ISA/build identity, current architecture/clock/ARCHSEL status and switch count, enable or disable framed multiplexing for the host terminal UI, show command help, or leave the shell.*

# 4. Multiplexed Multi-Window Terminals (`mux.py`, `term.py`, `xfer.py`)

## 4.1 One UART Wire, Up to 8 Dynamic App Windows

The RP2350 has a single 115200 8N1 serial link (UART0 on `GPIO0`/`GPIO1`)
bridged to Linux via the XV-Link CMSIS-DAP probe (`/dev/ttyACMx`). Terminal
channels are completely decoupled from CPU count:

*Codebase involved:*

- UART board initialization and console output in the µOS++ board sources (`tests/platforms/cortexm-pico2/glue/uart.cpp`, `tests/platforms/riscv-pico2/src/uart.cpp` in the kernel clone)
- `main.cpp`
- host-side serial access in `mux.py`
- `term.py`
- `xfer.py`

*Explanation: All console I/O physically goes through one UART at 115200 baud over USB using the debug probe’s serial bridge. Logical terminal channels are software streams on top of that single wire and are unrelated to how many CPU cores exist.*

- **Channel `0`:** always the root shell (`rp2350-arm:/# ` or
  `rp2350-riscv:/# `).

*Codebase involved:*

- `main.cpp` shell thread and prompt strings
- `mux.py` channel assignment/display

*Explanation: Logical channel zero is reserved for the interactive kernel shell. The prompt text shows which ISA the root kernel booted with.*

- **Channels `1..8`:** assigned lazily on the **first** `puts`/`getc` call of
  an app (ARM or RISC-V) and closed automatically on exit or `kill`. Headless
  apps (like `quiet-arm.elf`) open **zero** windows.

*Codebase involved:*

- per-process channel handling and syscall `puts`/`getc` in `main.cpp`
- `unix_abi.h`
- `tests/rp2350-unix-lite/apps/quiet.c`/`apps_rv/quiet_rv.c`
- `mux.py` open/close frame handling

*Explanation: An app gets a terminal window number only when it first writes or reads console input. Exiting or killing it closes the pane; an app that never touches the terminal consumes no channel.*

- **Atomic framing (`mux on`):** frames are bracketed by ASCII `RS` (`0x1E`)
  and `US` (`0x1F`) under RP2350 SIO spinlock 1 so dual-core prints never
  interleave:

*Codebase involved:*

- framing code and UART lock (SIO lock 1) in `tests/rp2350-unix-lite/main.cpp`
- host parser in `mux.py`

*Explanation: When multiplexing is on, output is wrapped in control-byte frames, and a hardware spinlock serializes frame emission so two cores printing at the same time cannot mix their bytes.*

  - Board → PC: `<RS><ch><text><US>` (data), `<RS>O<ch><pid>:<name><US>`
    (open pane), `<RS>C<ch>[K:]<exit><US>` (close pane).

*Codebase involved:*

- frame emit helpers in `main.cpp`
- frame decoder and pane lifecycle in `tests/rp2350-unix-mixt/mux.py`

*Explanation: The board sends framed messages to the PC: text for a channel, a notification to open a pane with pid/name, or a notification to close a pane including exit status (and a kill marker).*

  - PC → Board: plain bytes go to the root shell; `<RS>I<ch><keys><US>` routes
    keystrokes directly into app `<ch>`'s 64-byte stdin ring (`sys->getc()`).

*Codebase involved:*

- RX state machine and per-channel input queues in `main.cpp`
- `unix_abi.h` (`getc`/`getc_nonblock`)
- host key routing in `mux.py`/`term.py`

*Explanation: Host keystrokes typed with no framing go to the shell; framed input messages carry key bytes destined for a particular app channel’s small input ring buffer, which the app reads via `getc`.*

## 4.2 Host Views & XV-Link Probe Reliability Fixes

- **Split-screen TUI (`./shell.sh --root arm --mux`):** left pane = shell,
  right stack = live app windows; switch keyboard focus with `Ctrl-W`, `F2`, or
  mouse click; `PgUp`/`PgDn` or the mouse wheel scrolls each pane's own
  scrollback; `Ctrl-K` clears exited panes; a mouse drag copies text
  (OSC 52 / `wl-copy` / `xclip`), a middle or right click or the terminal's
  paste types it into a window, paced; `Ctrl-]` quits cleanly (sends
  `mux off`).

*Codebase involved:*

- `mux.py` TUI implementation and input handling
- `shell.sh` `--mux` flow
- board `mux on|off` command in `main.cpp`

*Explanation: The TUI presents the shell on the left and active app terminal panes stacked on the right, allowing focus switching and pane cleanup from the keyboard or mouse. Quitting sends a command to turn multiplexing off on the board.*

- **Linux PTYs (`./shell.sh --root riscv --pty`):** exposes `/tmp/rp2350-root`
  and dynamic `/tmp/rp2350-tty1..N` for standard terminal tools (`screen`,
  `tio`, `cat`).

*Codebase involved:*

- `mux.py --pty` (PTY creation/forwarding)
- `shell.sh --pty`
- board framing in `main.cpp`

*Explanation: Instead of its own split-screen UI, the host tool can create pseudo-terminal device nodes on Linux so ordinary terminal programs can attach to the root shell or individual app channels.*

- **Plain terminal (`./shell.sh --root arm` / `--attach`) & file transfer
  (`--push` / `--pull` / `--cmd`):** exclusive `TIOCEXCL` serial access via
  `term.py` and `xfer.py`.

*Codebase involved:*

- `shell.sh` (mode selection)
- `term.py`
- `xfer.py`

*Explanation: In plain mode the host gives exclusive access to the serial device and simply relays terminal bytes; upload/download/command helpers use the same exclusive access and device protocol.*

- **XV-Link (`0416:5951`) 1 KB ring-buffer fix:** if >1 KB arrives while
  `/dev/ttyACMx` is closed, XV-Link's internal CDC-ACM ring wraps by 1 KB
  because Linux `cdc_acm` skips USB `SET_LINE_CODING` when reopening at cached
  `115200`.

*Codebase involved:*

- host tools `mux.py`
- `term.py`
- `xfer.py`
- detailed notes in `docs/TLB-SMMU-MIXT.md` and `mmu/docs/RP2350-PIZERO-SDSWAP.md`

*Explanation: The debug probe’s USB-CDC serial endpoint has an internal receive ring that can wrap when the host port is reopened at the same baud without re-sending line settings, causing lost/misaligned boot output.*

All host tools (`mux.py`, `term.py`, `xfer.py`) automatically
  bounce **`9600 → 115200`** on open to force `SET_LINE_CODING` and reset the
  probe to 0-byte lag, `main.cpp` pauses 2 s before printing in `INTERACTIVE_SHELL=ON`
  builds, and `shell.sh` auto-detects `/dev/serial/by-id/*XV-Link*`.

*Codebase involved:*

- serial-open routines in `mux.py`
- `term.py`
- `xfer.py`
- `main.cpp` `INTERACTIVE_SHELL` delay
- `shell.sh` device auto-detection

*Explanation: The tools briefly change baud then restore it so Linux sends a line-coding request that resets the probe’s ring. The firmware also delays boot output slightly in interactive builds, giving the host time to attach, and the launcher discovers the probe by stable USB identity.*

# 5. Building, Flashing & OpenOCD Workflow

## 5.1 Everyday Launcher (`shell.sh`)

```sh
cd micro-os-tlb-smmu-code-reloc-dyn
xpm install                          # once: compilers + OpenOCD (Section 5.3)
scripts/clone-deps.sh                # once: fetch µOS++ (Section 5.3)

./shell.sh --root arm --mux          # ARM root (PSRAM DMA + SPI1 42M)
./shell.sh --root riscv --mux        # RISC-V root (same defaults)
./shell.sh --root arm                # plain terminal (full boot log)
./shell.sh --root arm --sdio         # opt-in PIO 4-bit SDIO @ 41.66M
./shell.sh --mux                     # attach split-screen UI (no flash)
./shell.sh --push myapp-arm.elf          # upload custom app over UART0
```

*Codebase involved:*

- `shell.sh`
- `mux.py`
- `xfer.py`
- `CMakeLists.txt`, `CMakePresets.json`
- `scripts/clone-deps.sh`

*Explanation: `shell.sh` is the single entry point that chooses the root ISA, decides SD driver mode, builds the right ELF, flashes it through OpenOCD, and optionally starts the host terminal UI or uploads a file to the already-running board. `--mux` attaches split-screen UI, `--sdio` opts into the PIO SDIO backend, and `--push` sends a user app over UART0 without reflashing the OS.*

## 5.2 How OpenOCD Safely Flashes Both ARM and RISC-V Images

Switching between ARM and RISC-V firmware uses a **two-step OpenOCD sequence**
through the XV-Link CMSIS-DAP probe (`0416:5951`, SWD 2 MHz, `FLASHSIZE
0x1000000`, executed automatically by `shell.sh`):

*Codebase involved:*

- `shell.sh` OpenOCD invocations and comments
- OpenOCD target config referenced by the script (`target/rp2350.cfg`)
- hardware probe setup documented in `mmu/docs/RP2350-PIZERO-SDSWAP.md`/`docs/TLB-SMMU-MIXT.md`

*Explanation: The probe talks SWD at 2 MHz to the RP2350 and treats the 16 MB Flash as `0x1000000` bytes. Because a running RISC-V image can disable the Arm debug path, flashing uses two OpenOCD invocations: a rescue reset first, then the actual program/verify/run step.*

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

*Codebase involved:*

- `shell.sh` Step 1 command (`set RESCUE 1`)
- this is a probe/ROM feature
- not project firmware

*Explanation: The first OpenOCD run triggers RP2350’s boot-ROM rescue mechanism so the chip halts before user firmware runs and the Arm debug port becomes reachable regardless of the last flashed architecture.*

2. **Clean dual-core program:** halts `rp2350.cm0`, forces `ARCHSEL = 0`
   (`mww 0x40120158 0`), pulses `PSM_FRCE_OFF.PROC1` (`0x40018004` bit 24) so
   Core 1 re-attaches cleanly (`rp2350.cm1 arp_examine`), then runs
   `reset init; program $ELF verify; reset run; shutdown`.

*Codebase involved:*

- `shell.sh` Step 2 OpenOCD command sequence
- register addresses also documented in `main.cpp`/`docs`

*Explanation: The second OpenOCD run halts Core 0, writes zero to the architecture-select register so both cores are treated as Arm for debugging, pulses the Core 1 power/reset force-off bit so it reattaches cleanly, then performs normal reset-init, Flash program+verify, reset-run, and shutdown.*

   - *RISC-V note:* right after `reset run`, a RISC-V `IMAGE_DEF` switches the
     cores to Hazard3 and drops the Arm DAP, so OpenOCD exits with status 1
     even though flashing succeeded; `shell.sh` checks for `Verified OK` in
     OpenOCD's log.

*Codebase involved:*

- `shell.sh` (`OCD_LOG`, `Verified OK` check, exit handling)
- RISC-V boot selection comes from the RP2350 `IMAGE_DEF` embedded by the RISC-V build (`image-def.S` in UOS RISC-V sources)

*Explanation: If the programmed image boots RISC-V, the debug access port disappears when the cores change ISA, making OpenOCD report an error after the successful verify/run. The script therefore ignores OpenOCD’s exit status and greps the log for the Flash verification success message.*

3. **Automated semihosting run & live SWD inspection:** `run.sh` of the wider tree (`mmu/tlb_smmu/tests/rp2350-unix-lite/run.sh`)
   (in the original `mmu/tlb_smmu/tests/` tree, not in this folder) replaces `-c "reset run"` with `-c "reset init" -c "targets rp2350.cm0"
   -c "arm semihosting enable" -c "resume"` for `INTERACTIVE_SHELL=OFF` ARM tests.
   Live status can also be read non-intrusively via `mdw` on `ARCHSEL_STATUS`
   (`0x4012015C`) or `UART0` registers (`0x40070018..30`).

*Codebase involved:*

- `run.sh` of the wider tree (`mmu/tlb_smmu/tests/rp2350-unix-lite/run.sh`; OpenOCD scripts)
- test harness via semihosting
- `ARCHSEL_STATUS`/UART mentions in docs and platform code
- test shell `tests/rp2350-unix-mixt/test-shell.py`

*Explanation: Automated test runs keep the target under OpenOCD with semihosting enabled instead of letting it reset freely, so the test can exit/report through the debugger. Engineers can also inspect architecture-switch status or UART state by reading memory-mapped registers over SWD without stopping or modifying firmware.*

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

*Codebase involved:*

- `package.json` (xPack tools)
- `scripts/clone-deps.sh`
- `patches/micro-os-plus-iii/`
- `CMakeLists.txt`
- `CMakePresets.json`
- `cmake/toolchains/`
- `shell.sh`

*Explanation: One CMake configure + build per root, with `-D` options, drives the µOS++ packages, the library, the guest supervisor, the apps, the seeding pack and the final OS ELF. `shell.sh` runs it with the selected options.*

| Option (`-D`) | Default | Effect |
|---------------|------------------|-------------------------------------------------------------------|
| `SYS_KHZ` | `250000` | RP2350 system clock (`250 MHz`); PSRAM QMI auto-tunes to `125 MHz` |
| `SD_PIO_SDIO` | `OFF` (`--spi`) | `OFF` = hardware `SPI1` (default, zero power-cycle quirks); `ON` = opt-in `PIO0` 4-bit SDIO (`--sdio`) |
| `SD_SPI_MHZ` | `42` (`41.66 MHz`) | microSD bus clock (`25`, `32`, or `42` MHz) |
| `INTERACTIVE_SHELL` | `ON` (presets, `shell.sh`) | `ON` = run the boot self-test (348 checks on ARM with four paged fixtures, **351** on RISC-V with all ten paged+overlay fixtures at 512 KB; arena-off RISC-V 321) then open interactive board shell; `OFF` = automated exit via `run.sh` |
| `frames_kb` (`os_config.json`, not `-D`) | `128` | TLB frames; with the pool, one SRAM arena the TLB uses except what the pool holds (`frames_min_kb`, 64: the TLB's floor) |
| `code_arena_kb` (`os_config.json`, not `-D`) | `512` | executable code arena after the PSRAM heap/library area (current JSON `512` = 128 pages; `0` disables the arena/runtime), taken from swap (multiple of 4 KB, 0–4096, ≤65535 pages); derives `CODE_ARENA_BASE`, `CODE_ARENA_PAGES`, `CODE_ARENA_META_KB` (reserved 4 KB PSRAM staging slot + 16 B/page `code_page_t`; active page-in staging is 4 KB SRAM), `CODE_ARENA_STAGING_BASE`, `CODE_ARENA_DESC_BASE`, validates `lib_area_kb + psram_heap_kb + code_arena_kb + CODE_ARENA_META_KB <= 4096`, and moves `TLB_PSRAM_SWAP_OFF` / generated `PSRAM_SWAP_MB_STR`; `codetest` enabled when > 0 |
| `UNIX_SWAP_KIND` | `TLB_SWAP_TIERED` | PSRAM fast swap (nominal 5.5/6.5 MiB, 1,400/1,656 usable 4 KB slots; with `code_arena_kb = 0` (arena off)) + 1 GB microSD cold spill (override with `-DEXTRA_DEFS=UNIX_SWAP_KIND=TLB_SWAP_SDCARD` or `TLB_SWAP_PSRAM`) |

*Codebase involved:*

- `PICO2_SYS_CLK_KHZ=${SYS_KHZ}` in `cmake/board-rp2350-*.cmake`
- board clock/PSRAM initialization in the µOS++ board sources (`clocks.cpp`, `psram.cpp`)
- `backend_memory.c` QMI tuning

*Explanation: This sets the CPU/system frequency used for clock dividers and timing; the QSPI memory interface is configured to half that for PSRAM at 125 MHz.*

*Codebase involved:*

- `SD_PIO_SDIO` option, used in `tlb_smmu/CMakeLists.txt`
- compile selection between `backend_sdcard.cpp` and `backend_sdio_pio.cpp`
- `uos_smp.h`/port initialization
- `shell.sh --spi/--sdio`

*Explanation: Selects which microSD backend is compiled and used at boot. SPI1 is the safe default; PIO SDIO uses four data pins for speed and needs a card power cycle when changing modes from SPI.*

*Codebase involved:*

- `SD_SPI_MHZ` option, used in `tlb_smmu/CMakeLists.txt`
- `backend_sdcard.cpp`/`backend_sdio_pio.cpp` clock divider calculation
- `shell.sh --sd-mhz`

*Explanation: Chooses the SD clock divisor. Changing it reconfigures the root's build folder, and CMake recompiles the files it affects.*

*Codebase involved:*

- `INTERACTIVE_SHELL` option in `CMakeLists.txt`
- `main.cpp` self-test and shell loop
- `mmu/tlb_smmu/tests/rp2350-unix-lite/run.sh` (wider tree)
- `test-shell.py`

*Explanation: In interactive mode the firmware runs its built-in self-test, prints results, then enters the command shell. In non-interactive mode it runs the automated test path and exits/reports via semihosting for regression runs.*

*Codebase involved:*

- `frames_kb` in `os_config.json` (`cmake/os-config.cmake`)
- `s_sram[(FRAMES_KB + SRAM_POOL_KB) << 10]` in `main.cpp`, `tlb_frames_lend` in `tlb_core.c`
- `TLB_MAX_FRAMES`/frame arena config in `tlb_smmu.h` and ports
- Clock-LRU in `tlb_core.c`

*Explanation: With the pool size it sets the SRAM arena (384 KB on ARM at current `code_arena_kb = 512`, 388 KB with arena off). The TLB uses every 4 KB frame of it that no process block covers, and keeps at least `frames_min_kb` (64 KB, 16 frames): the number of resident virtual pages follows the apps' memory use.*

*Codebase involved:*

- `tlb_swap_kind_t` (`TLB_SWAP_NONE/PSRAM/SDCARD/TIERED`) in `tlb_smmu/include/tlb_smmu/uos_smp.h`
- `backend_tiered.c`
- configuration in `rp2350_uos_smp.cpp`/`rp2350_uos_smp_rv.cpp` and `main.cpp`

*Explanation: Selects the swap backend configuration: tiered PSRAM+SD, SD-only, or PSRAM-only. The default uses PSRAM first and spills to SD only when the PSRAM tier is full.*

*Codebase involved:*

- `code_arena_kb` in `os_config.json`, `cmake/os-config.cmake`
- derived `CODE_ARENA_BASE`, `CODE_ARENA_PAGES`, `CODE_ARENA_META_KB`, `CODE_ARENA_STAGING_BASE`, `CODE_ARENA_DESC_BASE`, `TLB_PSRAM_SWAP_OFF`, `PSRAM_SWAP_MB_STR`
- `tlb_smmu/code_vmem.c`, `tlb_smmu/include/tlb_smmu/code_vmem.h`, `tests/code-vmem/`

*Explanation: Executable code arena after the PSRAM heap/library area (current JSON `512`; `0` disables the arena/runtime). A nonzero value inserts the arena plus a reserved 4 KB PSRAM staging slot and 16-byte-per-page `code_page_t` metadata block before the swap tier (active page-in staging is the 4 KB SRAM `s_code_stage`; enabling the arena shrinks the shared SRAM arena by 4 KB while total SRAM is unchanged), shifting `TLB_PSRAM_SWAP_OFF` and reducing nominal swap; configure validates `lib_area_kb + psram_heap_kb + code_arena_kb + CODE_ARENA_META_KB <= 4096`, multiple of 4, 0–4096, at most 65535 pages. The portable code-VMEM core is host-tested with `make -C tests/code-vmem test` (191 checks covering allocator, fault state machine, BUSY, eviction/pinning/can_evict, mixed ISA and CRC); runtime code-manager callbacks/hooks, `codetest` and `code` compile only when `CODE_ARENA_PAGES > 0` (otherwise `codetest` prints a disabled message). When enabled, `UNIX_CODE_PAGED` native and guest apps (page-separated layout; fixtures `tests/rp2350-unix-mixt/paged/`: `paged.c` and normal libunix `paged_main.c`) stream-link on first `exec` into a persistent `FK_APP` Flash extent (`dyn-share-objhdr-v5`) with per-page CRC-32 manifests verified on page-in and by `flash check`, reuse the cached arena `code_base` span on later runs (`code_vmem_alloc_span_at`), keep a PSRAM `Cache Data` globals block, install fixed RO pages resident/pinned and page RX pages in through the SRAM staging buffer with LRU eviction/refill and guest code-fault forwarding (`RV_RPC_CODE_FAULT`); the older PSRAM-backed `paged_load` remains the no-Flash fallback. OS-decided dynamic process admission (`MAX_PROC_SLOTS = 16`, pool descriptors, runtime library windows, dynamic guest tasks, optional `max_procs` cap default 0) is also implemented. General SCL arbitrary-layout loading, PSRAM/SD code backings and libraries inside paged apps remain future work.*

**What one root build compiles (µOS++-style INTERFACE libraries):**

1. **µOS++ IIIe SMP:** `micro-os-plus::iii` (the kernel), plus
   `micro-os-plus::cortexm-rp2350` and `micro-os-plus::soc-rp2350` (ARM root)
   or `micro-os-plus::riscv` (RISC-V root). The board target
   `micro-os-plus::board` is in `cmake/board-rp2350-arm.cmake` /
   `cmake/board-rp2350-riscv.cmake`. It holds the kernel's
   `tests/platforms/cortexm-pico2` / `riscv-pico2` files, the pins, the clock
   and the CPU flags.

*Codebase involved:*

- `CMakeLists.txt` (adds the clones in `build/xpacks/@micro-os-plus/`)
- `cmake/board-rp2350-arm.cmake`
- `cmake/board-rp2350-riscv.cmake`
- the packages' own `CMakeLists.txt`

*Explanation: The RTOS and the board support are the µOS++ packages' INTERFACE libraries. Their sources are compiled into the one image, with the image's flags.*

2. **MMU library `tlb-smmu::tlb-smmu`** (`tlb_smmu/CMakeLists.txt`): the
   sources for the root's ISA (`tlb_mpu.c` + `tlb_fault_m33.S`, or
   `tlb_pmp_rv.c`), plus the SD backend chosen by `SD_PIO_SDIO`. They are
   compiled into the image; there is no `.a`. The linker script finds their
   objects by path (`*/tlb_smmu/src/*`) and puts that code in SRAM. The same
   library carries the portable code-VMEM core `tlb_smmu/code_vmem.c` and
   `tlb_smmu/include/tlb_smmu/code_vmem.h`; its host test is
   `make -C tests/code-vmem test` (191 checks). When `CODE_ARENA_PAGES > 0`,
   the OS build also compiles the code-VMEM manager, install/cache callbacks
   and ARM UsageFault / RISC-V illegal-instruction hooks in
   `tests/rp2350-unix-lite/main.cpp` (called from the ARM UsageFault handler
   in `rp2350_uos_smp.cpp` and `tlb_emulate_rv.c`), plus the `codetest` shell
   command and `code [info|stats|limit|evict|reset]`; with
   `code_arena_kb = 0` `codetest` prints a disabled message.
   With `code_arena_kb > 0`, `UNIX_CODE_PAGED` native and guest apps
   (fixtures `tests/rp2350-unix-mixt/paged/`: `paged.c` and normal libunix
   `paged_main.c`, both ISAs) stream-link on first `exec` directly into a
   persistent `FK_APP` Flash extent (`dyn-share-objhdr-v5`) with a per-page
   CRC-32 manifest verified on page-in and by `flash check`, reuse the cached
   arena `code_base` span on later runs (`code_vmem_alloc_span_at`), keep
   globals in a persistent PSRAM `Cache Data` block, copy fixed RO pages
   resident/pinned and demand-page RX pages via the same hooks (Flash XIP →
   4 KB SRAM `s_code_stage` → cached PSRAM arena); LRU eviction/refill, BUSY
   retry, guest code-fault forwarding (`RV_RPC_CODE_FAULT`), kill/exit
   cleanup and multi-core locking are implemented while the Flash entry
   stays cached, and the older PSRAM-backed `paged_load` remains the no-Flash
   fallback. Dynamic process admission is implemented up to
   `MAX_PROC_SLOTS = 16` (pool-allocated descriptors, runtime library-window
   bitmap, dynamic guest tasks, optional `max_procs` cap default 0). General
   SCL arbitrary-layout page-aware loading, PSRAM/SD code stores and `.lib`
   modules inside paged apps remain future work. Design/status:
   `code-vmem-smmu.md` §3.1.3.1/§11.

*Codebase involved:*

- `tlb_smmu/CMakeLists.txt`
- sources under `tlb_smmu/src/`
- `tlb_smmu/code_vmem.c`, `tlb_smmu/include/tlb_smmu/code_vmem.h`
- `tests/code-vmem/` (host test, 191 checks)
- `tests/rp2350-unix-mixt/paged/` (`UNIX_CODE_PAGED` native/guest fixtures: `paged.c`, normal libunix `paged_main.c`, both ISAs)
- `tests/rp2350-unix-lite/main.cpp` (code-VMEM manager and `codetest`, only when `CODE_ARENA_PAGES > 0`)
- `tlb_smmu/src/tlb_emulate_rv.c`, `tlb_smmu/src/ports/rp2350_uos_smp.cpp` (RISC-V / ARM trap hooks)
- linker scripts `unix.ld` / `root-rv/unix_rv.ld`

*Explanation: The software-MMU library is an INTERFACE library too. The SD mode only changes which backend file it lists, so CMake recompiles what that affects. The portable code-VMEM core (also host-tested) supports the opt-in executable code arena; the runtime manager, trap hooks and `codetest` probe are compiled only when `CODE_ARENA_PAGES > 0`, leaving `code_arena_kb = 0` (arena off) behavior unchanged.*

3. **Opposite-ISA guest supervisor:** compiles `rv_sup.bin` (with
   `riscv-none-elf-gcc`, for ARM root) or `arm_sup.bin` (with
   `arm-none-eabi-gcc`, for RISC-V root) and embeds it as a C array.

*Codebase involved:*

- `cmake/guest-apps.cmake` (builds `rv_sup.bin` from `tests/rp2350-unix-lite/rv_sup/`, or `arm_sup.bin` from `tests/rp2350-unix-mixt/arm_sup/`)
- generated header arrays consumed by `main.cpp`

*Explanation: The build always produces the small monitor for the other architecture and converts its raw binary into a C array included in the OS image, so the kernel can copy it into SRAM when it needs to switch Core 1.*

4. **The apps:** `cmake/guest-apps.cmake` (`app_elf()`) builds libunix for
   both ISAs, then every app of `apps/`, `apps_rv/`, `solver/` and
   `tests/rp2350-unix-mixt/` into a relocatable `.ELF` (at most the 12 MB app store size; the kernel image must fit below it).
   Then `cmake/seed-apps.py` packs them into `build/<root>/gen/seed_apps.h`
   (`seed_apps_rv.h` for the RISC-V root), so the board seeds FAT32
   Partition 1 at boot. Only the apps chosen with `APPS` / `EXTRA_APPS` are
   built in (`shell.sh`: none by default; `--all`: all 58 apps and 34 libraries).

*Codebase involved:*

- app sources `tests/rp2350-unix-lite/apps/`, `apps_rv/`, `tests/rp2350-unix-mixt/`
- libunix `tests/rp2350-unix-lite/libunix/`
- the section-merging script `apps/app_elf.ld`
- `cmake/guest-apps.cmake` (`app_elf()`, `sup_bin()`)
- `cmake/seed-apps.py`
- seed loader in `main.cpp`/`fat32.cpp`

*Explanation: The build compiles the apps for their ISA as relocatable ELF objects (`gcc -r`), with libunix, and generates a C header that embeds them in the OS image. At boot the OS writes them into the FAT32 filesystem.*

5. **Board OS & shell ELF:** compiles `main.cpp` and `fat32.cpp` together
   with the libraries above. The result is `build/arm/rp2350-unix-lite.elf`
   (ARM root) or `build/riscv/rp2350-unix-mixt-rv.elf` (RISC-V root).

*Codebase involved:*

- `CMakeLists.txt` (`add_executable`, flags, link options)
- `tests/rp2350-unix-lite/main.cpp`
- `fat32.cpp`
- linker scripts `unix.ld` / `root-rv/unix_rv.ld`

*Explanation: Finally the OS source, the filesystem driver, the RTOS sources and the software-MMU library are linked into the bootable ELF for the selected root architecture.*

**Standalone app iteration without reflashing:** once the board shell is
running, you only rebuild your app (Section 6.4) and upload its `.ELF` live
over UART0 with `./shell.sh --push myapp-arm.elf`, then run `exec myapp-arm.elf`
immediately in the shell.

*Codebase involved:*

- `shell.sh --push`
- `xfer.py` upload protocol (CRC32)
- shell `rx`/`exec` handlers in `main.cpp`
- FAT32 file writes in `fat32.cpp`

*Explanation: App development does not require rebuilding or flashing the OS: build the app's `.ELF`, push it into FAT32 via the serial link, and launch it from the existing shell.*

## 5.4 Board OS / Shell Linker Scripts (`unix.ld` & `unix_rv.ld`)

Both roots (`rp2350-unix-lite/unix.ld` for ARM, `root-rv/unix_rv.ld` for
RISC-V) declare **three** `MEMORY` regions instead of the usual two, adding a
`256M` virtual region (`VRAM`) and reserving top SRAM for the opposite-ISA
guest supervisor + `0x2007F000` mailbox:

*Codebase involved:*

- `tests/rp2350-unix-lite/unix.ld`
- `tests/rp2350-unix-mixt/root-rv/unix_rv.ld`
- mailbox/supervisor symbols in `shared/guest_bridge.h`
- `rv_bridge.h`

*Explanation: Beyond Flash and SRAM, the linker scripts define a 256 MB virtual-memory output region so large globals can be placed there, and they shrink the usable RAM region to leave room at the top of SRAM for the guest supervisor, shared RPC mailbox, and stack.*

```ld
/* ARM root (unix.ld) — RISC-V root (unix_rv.ld) differs only in sizes */
MEMORY {
  FLASH (rx)  : ORIGIN = 0x10000000, LENGTH = 16M
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 496K /* RV32 root: 488K */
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
  .heap (NOLOAD)    : ALIGN(8) { . += 0x8000; } > RAM /* 32 KB ARM; RISC-V uses rest of RAM */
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

*Codebase involved:*

- `unix.ld`
- `unix_rv.ld`
- memory geometry also summarized in `tlb_smmu.h` and `docs/TLB-SMMU-MIXT.md`

*Explanation: The memory map matches the RP2350B: 16 MB Flash at its XIP base, SRAM at 0x20000000 with either 8 KB or 16 KB reserved at top depending on root, and the virtual window at 0x60000000.*

*Codebase involved:*

- `unix.ld`/`unix_rv.ld` `.text`/`.rodata` sections
- `main.cpp` embedded seed app arrays
- RISC-V `image-def.S`

*Explanation: Boot vectors and the RP2350 image-definition block go into Flash, while ordinary cold code stays in Flash for XIP and hot software-MMU code is excluded so it can be placed separately in RAM. Read-only data, including seeded apps, also lives in Flash.*

*Codebase involved:*

- `unix.ld`/`unix_rv.ld` `.data` section and startup copy code in UOS startup/psram init (`psram.cpp`)
- `tlb_smmu/src/tlb_core.c`
- `tlb_emulate.c`
- `backend_memory.c`
- `mat-arm`/fault timing notes in `mmu/docs/TLB-SMMU.md`

*Explanation: Initialized data is stored in Flash but copied to SRAM at startup. The hot trap handler, soft-TLB code, and PSRAM init helper are deliberately linked into this copied region so they execute without Flash XIP latency.*

*Codebase involved:*

- `unix.ld`/`unix_rv.ld`
- `rp2350_uos_smp.cpp` / `rp2350_uos_smp_rv.cpp` (heap/new routing); app stacks in `unix_abi.h` / `main.cpp`

*Explanation: Zero-initialized kernel data goes in SRAM, and small explicit heap/stack regions are reserved. Tiny stack/heap sizes reinforce that large app/kernel allocations must live in virtual memory rather than SRAM.*

*Codebase involved:*

- `.vram_data`, `.vram_bss` sections — `tests/rp2350-unix-lite/unix.ld`, `tests/rp2350-unix-mixt/root-rv/unix_rv.ld`
- `TLB_VRAM_BSS`, `TLB_VRAM_DATA` macros — `tlb_smmu/include/tlb_smmu/uos_smp.h` / app-linker headers
- `tlb_uos_smp_init()` registration — `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp`
- `vtest` — `tests/rp2350-unix-lite/main.cpp`

*Explanation: Global data assigned to virtual-memory sections is page-aligned in the 0x60000000 region. `.vram_data` has Flash initial contents to copy in; `.vram_bss` is NOLOAD, meaning the binary stores no zero bytes and the OS register the range as demand-zero at boot.*

**Why each piece matters:**

- **`.embedded_block` in `FLASH`:** carries the RP2350 `IMAGE_DEF` block telling
  the boot ROM whether to start both cores as Arm Cortex-M33 or Hazard3 RISC-V.

*Codebase involved:*

- `unix.ld` / `unix_rv.ld` (`KEEP(*(.embedded_block))`); UOS RISC-V `image-def.S` / build definitions; `cmake/board-rp2350-*.cmake`

*Explanation: The RP2350 boot ROM reads a small metadata block at the start of the image to choose CPU architecture and boot behavior before running any code. Keeping it in Flash ensures the ROM can find it.*

- **Top-of-SRAM reservation:** `RAM` stops at `496K` (`0x2007C000`) on the ARM
  root (leaving 16 KB: 8 KB `rv_sup` slot (5,796 B; its C++ runtime is the
  separate `rv_sup_xip` in flash), 4 KB gap, mailbox, and guest stack) and at
  `488K` (`0x2007A000`) on the RISC-V root (leaving 24 KB: 20 KB `arm_sup`
  slot (19,144 B), mailbox, and guest stack).

*Codebase involved:*

- `unix.ld` (496K) and `unix_rv.ld` (488K)
- `rv_sup/rv_sup.ld`
- `arm_sup/arm_sup.ld` (load addresses 0x2007C000/0x2007A000)
- `shared/guest_bridge.h` (`GUEST_BRIDGE` at 0x2007F000)

*Explanation: The linker’s RAM limit ends before the reserved top-of-SRAM region so ordinary kernel allocations can never overwrite the guest supervisor image, RPC mailbox, or its stack. Arm root needs less space because the RISC-V supervisor is smaller than the Arm one.*

- **Hot `libtlb_smmu` & `.psram_ram` in `RAM AT > FLASH`:** `EXCLUDE_FILE`
  moves `libtlb_smmu`'s fault handler and Soft-TLB into zero-wait-state SRAM
  for `~2.12 µs` TLB hits, and keeps `psram::init()` in SRAM so QMI direct-mode
  setup never stalls RISC-V Flash XIP.

*Codebase involved:*

- linker scripts `EXCLUDE_FILE`/section placement
- `unix.ld` / `unix_rv.ld` (`EXCLUDE_FILE`, section placement); `tlb_smmu/src/` fault/TLB code (objects selected by `*/tlb_smmu/src/*`); `.psram_ram` sources in the µOS++ board `psram.cpp`

*Explanation: Time-critical fault-handling code is executed from SRAM to avoid Flash cache latency, and PSRAM/QMI initialization is also in SRAM because QMI mode changes can invalidate Flash XIP while configuring the memory interface.*

- **`.vram_bss (NOLOAD) > VRAM`:** marks multi-megabyte virtual globals
  (`TLB_VRAM_BSS`, e.g. `16 MiB` in `vtest`) so OpenOCD never flashes 16 MiB of
  zeroes; at boot `tlb_uos_smp_init()` registers `[__vram_bss_start__ ..
  __vram_bss_end__]` as demand-zero virtual memory (`0 B` SRAM until touched).

*Codebase involved:*

- `__vram_bss_start__`, `__vram_bss_end__` linker symbols — `tests/rp2350-unix-lite/unix.ld`, `tests/rp2350-unix-mixt/root-rv/unix_rv.ld`
- `tlb_uos_smp_init()` — `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp`
- `tlb_mmap()` — `tlb_smmu/src/tlb_vma.c`
- `vtest` — `tests/rp2350-unix-lite/main.cpp`

*Explanation: A huge zero-initialized array costs no Flash image bytes and no SRAM upfront; the OS maps its virtual range as anonymous demand-zero pages, allocating SRAM only when the program first touches each page.*

- **Small `.heap`:** 32 KB on the ARM root and the rest of RAM above the boot
  stacks (~50 KB) on the RISC-V root; serves small RTOS/C++ objects (`< 8 KB`).
  Kernel allocations `>= 8 KB` from `new[]` are routed automatically to `VRAM`
  by the hybrid `pmr::memory_resource`; app allocations use the app heap,
  which grows from the SRAM pool (and, on ARM, the 1 MB PSRAM heap area).

*Codebase involved:*

- linker `.heap`
- port hybrid memory resource/new/delete overrides in `rp2350_uos_smp.cpp`/`rp2350_uos_smp_rv.cpp`
- `tlb_vmalloc`/`tlb_vmalloc_global` in `tlb_vma.c`

*Explanation: The kernel's SRAM heap is kept small (32 KB on ARM; whatever remains of RAM on RISC-V). Small objects need low latency and fit there; kernel allocations of 8 KB or more are redirected through the software MMU to virtual memory so they can spill to PSRAM/SD rather than exhausting SRAM.*

# 6. Userland App Development (`.ELF` apps, ARM & RISC-V)

## 6.1 The App File & Rules

Every app on FAT32 Partition 1 is an **`.ELF` file**: the relocatable object
the compiler makes with `-r` (`ET_REL`), with no packer and no host tool. At
`exec`, the OS:

- runs it from the flash code cache when it is there; on a miss it opens
  the `.elf` as a FAT `byte_source` and streams relocated code directly
  into the flash extent (SCL patch 0007 `measure_split_set_no_init` /
  `load_split_set_stream_no_init`), so file and code are not limited by the
  256 KB PSRAM app-area code part; the fallback without cache/PSRAM reads
  the file into the PSRAM app area or the SRAM pool's largest free block;
- runs it natively if its `e_machine` is the root's ISA, else as a guest on
  Core 1 — the app source does not need to know which root is booted;
- places its code in flash (or the PSRAM fallback); on the cache path its
  globals go to a PSRAM `Cache Data` block (or library window/fixed VA) while
  heap (starts at 8 KB) and main stack are separate SRAM pool blocks (sizes
  from `UNIX_APP_NEEDS` or the defaults); on the PSRAM fallback, globals +
  heap share one pool block and main stack another; without PSRAM code +
  globals + heap + stack share one block. Heaps grow (native up to 7 regions,
  guests up to 4 via RPC); admission is OS-decided up to `MAX_PROC_SLOTS = 16` (`max_procs = 0` optional cap); it resolves its imports
  by name and applies its relocations (SCL's `scl::reloc`; ARM `SHT_REL`,
  RISC-V `SHT_RELA`);
- calls `app_entry (sys, arg)`: libunix's `crt0` keeps `sys` and calls
  `main (argc, argv)`. The value `main` returns is the exit code.

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (`proc_spawn`, `elf_load`, `elf_placed_bytes`, `elf_needs`, `blk_alloc`, `proc_slot_t`)
- SCL `scl::reloc` (`build/xpacks/@dan-maio/SCL-shared-new`, patches 0001–0007 in `patches/SCL-shared-new/`, including streamed `measure_split_set_no_init` / `load_split_set_stream_no_init`)
- `tests/rp2350-unix-lite/libunix/crt0.c`
- `unix_args_t`, `unix_api_t` in `tests/rp2350-unix-lite/unix_abi.h`

*Explanation: The app file is what the compiler produces: sections, symbols and relocations, not yet at an address. On the flash-cache path the OS opens it as a FAT byte source, streams sections and relocations chunk by chunk into the flash extent (SCL patch 0007), and keeps only writable globals in the PSRAM `Cache Data` block; on the fallback it reads the file into the PSRAM app area or SRAM pool and copies sections there. Either way every address is fixed at `exec`, so an app can use global variables, constant tables with pointers and C++ vtables. The ELF header's machine field says whether it is ARM or RISC-V code, which decides native execution or the guest supervisor.*

The version-2 28-byte `.unix_needs` record (`UNIX_APP_NEEDS`: magic,
version, stack, heap, thread_stack, flags, overlay_pages; v1 accepted with
`overlay_pages = 0`) selects the code treatment flags discussed in Section
2.8. `UNIX_CODE_PAGED` opts a single-module page-separated app into the
code arena when `code_arena_kb > 0` (otherwise it falls back to the normal
cache/PSRAM path); `overlay_pages = N` reserves trailing window pages;
`UNIX_CODE_OVERLAY` marks a read-only overlay image loaded through
`sys_overlay_load()` and rejected by direct `exec`. Paged apps reject
`.lib` imports for now, while cached/in-SRAM apps keep full library/newlib
support.

*Codebase involved:*

- `tests/rp2350-unix-lite/unix_abi.h` (`UNIX_NEEDS_VERSION`, `unix_needs_t`, `UNIX_CODE_PAGED`, `UNIX_CODE_OVERLAY`)
- `tests/rp2350-unix-lite/libunix/unix.h` (`UNIX_APP_NEEDS` macro)
- `tests/rp2350-unix-lite/main.cpp` (`elf_needs`, `paged_flash_spawn`, `paged_overlay_load`)

*Explanation: App metadata describes not only resource sizes but also code treatment. The loader parses the versioned record early and uses its flags/layout checks to choose normal streamed caching, whole-app SRAM loading, paged code-arena execution or overlay-window validation, so the same ELF/build rules can serve all four code paths without a separate file format.*

**Stacks & float:** 16 KB main stack (4 KB for a native app's optional second
thread, taken from the pool when the app creates it; an app can ask for
other sizes with `UNIX_APP_NEEDS`). Arm apps use the hardware single-precision FPU (`-mfloat-abi=hard
-mfpu=fpv5-sp-d16`); Hazard3 has no FPU, so RISC-V apps link libgcc's soft
float into the app (`-lgcc`).

*Codebase involved:*

- `proc_slot_t` (`stack_lo`, `stack_sz`, `tstack`), `elf_needs`, `sys_thread_create` in `main.cpp`
- `tests/rp2350-unix-mixt/elf-app.mk` (`ARM_FLAGS`, `RV_LIBS`)

*Explanation: Each app has its own stacks in the SRAM pool. Floating point is done in hardware on Cortex-M33 and by library routines on Hazard3; those routines are inside each RISC-V app, so the same file runs on both roots.*

**C++:** apps of both ISAs may use global objects, `new` / `delete`,
exceptions and RTTI. The runtime is not in the app. It is in the OS of
each root for native apps, in `arm_sup` for ARM guests on the RISC-V root
(100 exported names, `arm_sup_exports.h`) and in `rv_sup` for RISC-V
guests on the ARM root (85 names, `rv_sup_exports.h`; its libsupc++ and
unwinder run from flash at `0x103F0000`). RISC-V unwinds with DWARF frame
tables: RISC-V code built with exceptions links the toolchain's
crtbegin/crtend, which register the module's tables at start.

*Codebase involved:*

- the native runtime and export table (both roots): `main.cpp` (`ELF_NATIVE_RT`, `g_app_exports`, `APP_RT_SYMBOLS`; RISC-V root: `os_eh_frames_init`, `app_register_frame_info`)
- the ARM guests' runtime: `tests/rp2350-unix-mixt/arm_sup/arm_rt.c`, `arm_exports.c`, `shared/arm_sup_exports.h`
- the RISC-V guests' runtime: `tests/rp2350-unix-lite/rv_sup/rv_rt.c`, `rv_exports.c`, `rv_sup.ld` (SRAM and flash parts), `shared/rv_sup_exports.h`
- examples `tests/rp2350-unix-mixt/cppdemo/`, `cppeh/`
- design: `docs/cpp_apps_design.md`, `docs/elf_combinations.md`

*Explanation: The C++ support code (memory allocation, exception unwinding, type information) lives once in the system; each app only names the functions it needs, and the loader connects those names to the system's code. For a guest this code sits in the guest supervisor on Core 1, since the app runs there: `arm_sup` for ARM apps, `rv_sup` for RISC-V apps. RISC-V describes how to unwind each function in DWARF tables, which each module hands to the one unwinder when it starts.*

## 6.2 How an App Is Built (`elf-app.mk`, `apps/app_elf.ld`)

`tests/rp2350-unix-mixt/elf-app.mk` holds the tools and the flags of both
ISAs; CMake builds the built-in apps the same way. The main points:

| | ARM | RISC-V |
|---|---|---|
| CPU flags | `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 -mlong-calls` | `-march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 -mcmodel=medany -mno-relax -msmall-data-limit=0` |
| link | `-r -nostdlib -Wl,--force-group-allocation -T apps/app_elf.ld` + libunix-arm | same + libunix-rv + `-lgcc` |
| after | `objcopy --strip-unneeded` | same |

- **`-fno-pic`, `-r`:** plain code with relocations; the OS fixes the
  addresses when it places the app, so there is no GOT and no PLT.
- **`-mlong-calls`** (ARM): an imported function is reached through a
  literal word, at any address.
- **`-mno-relax`** (RISC-V): the loader does not shrink code like a linker.
- **`apps/app_elf.ld`** merges the sections into a few (SCL loads at most 64
  per object, and C++ makes one per inline function), puts RISC-V's
  small-data sections into `.data` / `.bss` (apps do not own `gp`) and drops
  `.eh_frame`; `apps/app_elf_eh.ld` keeps it, for RISC-V code built with
  exceptions.
- **libunix** calls the OS only through `sys`, so a C app imports nothing.

*Codebase involved:*

- `tests/rp2350-unix-mixt/elf-app.mk`
- `tests/rp2350-unix-lite/apps/app_elf.ld`, `app_elf_eh.ld`
- `cmake/guest-apps.cmake` (`app_elf()`)
- `tests/rp2350-unix-lite/libunix/` (`Makefile`, `crt0.c`, `stdio.c`, `string.c`, `sys.c`)

*Explanation: A partial link (`-r`) gathers the app's code and libunix into one object without choosing addresses. The flags keep that object simple for the board's loader: no position-independent tricks, no linker-style code shrinking, and few enough sections. Because libunix reaches the OS only through the table it is given at start, a plain C app needs nothing else from the system.*

## 6.3 The 27-Entry System-Call ABI (`unix_abi.h`)

| Category | Calls | Highlights |
|--------------------|--------------------------------|------------------------------------------------|
| Terminal | `puts`, `put_hex`, `put_dec`, `getc`, `getc_nonblock` | First call opens an on-demand `mux.py` window |
| Virtual memory | `mmap`, `munmap`, `mprotect`, `vmalloc`, `vfree` | Up to 255 MB private space at `0x60000000`, auto-freed on exit |
| Bulk VRAM copy | `vread(va, dst, len)`, `vwrite(va, src, len)` | Copies whole 4 KB tiles/rows between VRAM and stack in one call (1 page lookup per page instead of 1 trap per float) |
| Shared memory & atomics | `shm_open`, `shm_close`, `shm_unlink`, `atomic_add` | Coherent 1 MB `0x6FF00000` IPC between Arm and RISC-V apps (under SIO spinlock 31) |
| Files, threads & control | `write_file`, `read_file`, `thread_create`/`join` (native), `getpid`/`getcpu`/`getasid`/`cycles`, `sleep_ms`, `yield`, `should_stop` | Check `should_stop()` for clean `kill`; yield/sleep in loops so guest apps share Core 1 cooperatively |
| Terminal | `puts`, `put_hex`, `put_dec`, `getc`, `getc_nonblock` | First call opens an on-demand `mux.py` window |

*Codebase involved:*

- `unix_api_t` and `unix_abi.h`
- syscall implementations and channel allocation in `main.cpp`
- host pane open/framing in `mux.py`
- apps use these through `sys->puts(...)` etc

*Explanation: Apps print text/numbers or read keyboard input through the syscall table rather than direct UART hardware. The first output/input call causes the host multiplexer to allocate a terminal pane for that process.*

*Codebase involved:*

- declarations in `unix_abi.h`
- libtlb_smmu APIs in `tlb_smmu/include/tlb_smmu/posix.h` and implementations `tlb_vma.c`
- per-process space/cleanup in `main.cpp`
- frame/swap reclamation in `tlb_core.c`

*Explanation: Apps can map anonymous pages, change protections, free mappings, and allocate/free blocks from their private virtual address space. When the process ends, the OS unmaps and reclaims its memory automatically.*

*Codebase involved:*

- `unix_api_t.vread`/`vwrite` in `unix_abi.h`
- implementations in `main.cpp` and guest proxy/supervisors (`arm_sup.c`, `rv_sup.c`)
- performance use in `solver/mat_arm.c`
- `mat_rv.c`
- page resolution in `tlb_core.c`

*Explanation: Instead of causing one protected-memory fault for every matrix element, an app asks the OS to copy a whole contiguous buffer in one syscall. The kernel resolves/walks each page endpoint and copies bytes efficiently.*

*Codebase involved:*

- declarations in `unix_abi.h`
- SHM implementation `tlb_shm.c`/`posix.h`
- atomic syscall and proxy in `main.cpp`
- `arm_sup.c`
- `rv_sup.c`
- `tlb_core.c`
- demo `apps/prod.c`+`cons.c`
- `apps_rv/prod_rv.c`+`cons_rv.c`
- `ipc_ring.h`

*Explanation: Apps can create named shared segments in the global window and call an atomic add that is serialized by the hardware SIO lock so Arm and RISC-V apps on different cores observe coherent updates.*

*Codebase involved:*

- declarations in `unix_abi.h`
- handlers and process/thread management in `main.cpp`
- guest cooperative schedulers in `arm_sup.c`/`rv_sup.c`
- file storage in `fat32.cpp`
- timers/DWT CYCCNT in startup/platform code

*Explanation: These syscalls let apps access FAT32 files, spawn/join threads when native SMP is available, query process/core/ASID/time, sleep or yield, and cooperatively notice kill requests so they exit cleanly. Guest apps on a single switched core must yield or sleep so the guest supervisor can schedule other apps and service the host.*

## 6.4 Build & Deploy a Custom App

```sh
cd tests/rp2350-unix-mixt/oper     # an example: one C++ source, both ISAs
make                               # oper-arm.elf (ARM) + oper-riscv.elf (RISC-V)
cd ../../..                        # back to micro-os-tlb-smmu-code-reloc-dyn
./shell.sh --push tests/rp2350-unix-mixt/oper/oper-arm.elf
./shell.sh --push tests/rp2350-unix-mixt/oper/oper-riscv.elf
# rp2350-arm:/# spawn oper-arm.elf oper-riscv.elf
```

*Codebase involved:*

- `tests/rp2350-unix-mixt/oper/` (`oper.cpp`, `Makefile`), `elf-app.mk`
- `shell.sh --push` → `xfer.py` push protocol
- board `rx` handler and `spawn` command in `main.cpp`
- FAT32 file write in `fat32.cpp`

*Explanation: `make` builds the same source twice, once per ISA, into two `.ELF` files. The host tool sends each over UART to the board's FAT32 filesystem; then the shell runs both at once, one natively and one as a guest on Core 1. A new app: copy the folder, rename, and change the source and the Makefile's names; step by step in `docs/new_app.md`.*

## 6.5 Built-In Apps and Libraries (58 `.elf` and 34 `.lib` files)

When built in (`shell.sh --all`, or `--apps`), every boot seeds these apps
onto FAT32 Partition 1: the 20 built-in apps (7 ARM + 7 RISC-V from `rp2350-unix-lite`; `mat-arm`/`mat-riscv` and the portable C++ `smp_mat_cpp_arm`/`smp_mat_cpp_rv` from `rp2350-unix-mixt/solver`; the portable C++ SHM producer/consumer loop `shm_cpp_prod-arm`/`shm_cpp_cons-riscv` from `rp2350-unix-mixt/shm_cpp`, which exits on `'x'` sent or received), and 11
from `rp2350-unix-mixt` (`oper-arm`/`oper-riscv`, `tpc-arm`/`tpc-riscv`, `tsnd-arm`+`trcv-arm` /
`tsnd-riscv`+`trcv-riscv`, `calc-arm`, `cppdemo-arm`, `cppeh-arm`; see `docs/TLB-SMMU-MIXT.md`
§8.5), plus 7 more from `rp2350-unix-mixt` (`uosapi-arm`, the µOS++ API;
`fmap-arm`/`fmap-riscv`, data files of the flash app store;
`insram-arm`/`insram-riscv`, code in SRAM; `big-arm`/`big-riscv`, 1,000
functions, over 40 KB; the optional `huge` fixture >300 KB code / >500 KB
file for streamed relocation), the 20 library test apps and the 34
libraries of `libs/` (10 apps and 17 libraries per ISA, Section 6.6).

*Codebase involved:*

- the generated `build/<root>/gen/seed_apps.h` (`cmake/seed-apps.py`)
- seed loader in `main.cpp`
- filesystem write in `fat32.cpp`
- app rules in `cmake/guest-apps.cmake`

*Explanation: The OS image can embed both architectures' example apps; during boot it writes the embedded ones into the SD card's FAT32 partition so they are available to the shell immediately. Which ones are embedded is chosen at build time (`shell.sh`: none by default, `--all`, `--apps`, `--app`).*

Beyond the 58-file default seed, the ten **paged/overlay fixtures** under
`tests/rp2350-unix-mixt/paged/` exercise the code-treatment layer: the four
base paged apps (`paged-arm`, `paged-riscv`, `paged-main-arm`,
`paged-main-riscv`: 10/10/20/28 pages with 9/9/19/27 RX pages plus one
fixed page) print `PAGED OK`/`PAGED MAIN OK`; the six overlay fixtures
(`paged-overlay-arm/riscv` with a 5-page base + 8-page window and
`paged-ovl-a/b-arm/riscv` 8-page read-only images) load A, switch to B at
the same window address, then reload cached A and print `PAGED OVERLAY OK`.
They are added with repeated `--app` options after
`make -C tests/rp2350-unix-mixt/paged all`; the boot self-test then reaches
351 pass / 0 fail / 4 skipped on RISC-V with all ten, and both roots pass
`test-shell.py` 54/54 (52/52 with only the four base paged fixtures).

*Codebase involved:*

- `tests/rp2350-unix-mixt/paged/` (`paged.c`, `paged_main.c`, `overlay_main.c`, `overlay_a.c`, `overlay_b.c`, `app_elf_paged.ld`, `Makefile`)
- README §7.5.1 (board test commands), `code-vmem-smmu.md` §11
- `tests/rp2350-unix-lite/main.cpp` (`paged_flash_spawn`, `paged_overlay_load`)

*Explanation: These extra fixtures prove the paged and overlay paths end to end: first-run Flash stream-link with per-page CRCs, cached `code_base` span reuse, guest fault forwarding, LRU eviction/refill under `code limit 4`, cleanup on kill/arena-full, and A/B/A overlay switching with cached overlay entries. They are not in the default seed because they are optional loader/feature tests and change the base image size when embedded.*

`hello-arm`/`hello-riscv` (4 MB VRAM + file I/O)

*Codebase involved:*

- `tests/rp2350-unix-lite/apps/hello.c`
- `apps_rv/hello_rv.c`
- syscalls `mmap`/`vread`/`vwrite`/`write_file` in `unix_abi.h` and `main.cpp`

*Explanation: The hello demo uses a 4 MB virtual-memory buffer and demonstrates FAT32 file reads/writes.*

, `quiet-arm`/`quiet-riscv`
(headless, zero windows)

*Codebase involved:*

- `tests/rp2350-unix-lite/apps/quiet.c`
- `apps_rv/quiet_rv.c`
- lazy channel allocation in `main.cpp`
- pane handling in `mux.py`

*Explanation: This app performs work without touching the terminal syscalls, so it is assigned no multiplexer window pane.*

, `case-arm`/`case-riscv` (interactive per-window keyboard
case-swap)

*Codebase involved:*

- `apps/case.c`
- `apps_rv/case_rv.c`
- `getc` syscall and per-channel input ring in `main.cpp`
- host key routing in `mux.py`/`term.py`

*Explanation: These demo apps read keys from their own terminal window and swap character case, testing per-process terminal input routing.*

, `smp-arm`/`smp-riscv` (8 MB SMP verifier; two threads when native)

*Codebase involved:*

- `apps/smpapp.c`, `apps_rv/smpapp_rv.c`
- `thread_create()`, `thread_join()`; process threads/affinity — `tests/rp2350-unix-lite/main.cpp`
- SMP ports — `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp`

*Explanation: A concurrency test that creates two threads sharing an 8 MB virtual buffer and verifies correct shared-memory/thread behavior across both cores. As a guest on Core 1 it has no second thread and does the work in one.*

, `prod-arm`+`cons-arm` /
`prod-riscv`+`cons-riscv` (cross-ISA lock-free POSIX SHM ring on `ipc0`)

*Codebase involved:*

- `apps/prod.c`
- `apps/cons.c`
- `apps_rv/prod_rv.c`
- `apps_rv/cons_rv.c`
- shared `apps/ipc_ring.h`
- SHM/atomic APIs in `tlb_shm.c`
- `unix_abi.h`
- `main.cpp`
- guest proxies in supervisors

*Explanation: A producer and consumer pair communicate through a ring buffer in named shared memory; the app can mix Arm and RISC-V producer/consumer builds because the shared region is coherent across ISAs.*

,
`vmem-arm`/`vmem-riscv` (16 MB swap stress)

*Codebase involved:*

- `apps/vmem.c`
- `apps_rv/vmem_rv.c`
- `tlb_core.c` swap/eviction
- `backend_tiered.c`
- `backend_memory.c`
- `backend_sdcard.cpp`/`backend_sdio_pio.cpp`
- `vtest` also in `main.cpp`

*Explanation: This test touches 16 MB of virtual memory, deliberately exceeding the PSRAM swap tier to exercise SD cold swap, PSRAM DMA, Clock-LRU eviction, and reclamation.*

, and `mat-arm.elf` (6.4 MB tiled Block LU
on Cortex-M33 FPU, **23.6 s**) + `mat-riscv.elf` (4.0 MB SOR on Hazard3 soft-float,
**13.4 s**)

*Codebase involved:*

- `tests/rp2350-unix-mixt/solver/mat_arm.c`
- `mat_rv.c`
- `mat_common.h`
- syscall `vread`/`vwrite` and `mmap` in `unix_abi.h`/`main.cpp`
- performance notes in `docs/TLB-SMMU-MIXT.md`

*Explanation: The two solver apps are realistic numerical benchmarks exercising VRAM, bulk copy syscalls, hardware vs software floating point, and the PSRAM swap tier without SD wear (measured with the 6.5 MB tier).*

.


## 6.6 Shared Libraries (`.lib` files)

A library (`name-arm.lib`, `name-riscv.lib`) is built like an app, an ELF
relocatable object with libunix and libgcc linked in and made local, but
without crt0. Its defined globals are its exports, its undefined ones its
imports. Nothing is declared ahead of time:

- **Finding:** `exec` takes the app's imports that the OS (or the guest
  supervisor) doesn't give, and looks for them in the card's library files
  of the app's ISA; each library found brings its own imports, until
  nothing more is missing (at most 15 libraries per app). Links go every
  way: app → library, library → library, library → app.
- **Sharing:** a library that imports nothing from the app is **shared**:
  linked once per process slot into the flash app store, its code run from
  flash, its globals in the slot's PSRAM window (64 KB), fresh for each
  process. A self-contained library marked with `.unix_share` is a global
  fixed-VA SMMU-aliased library (`FK_LIBSHARE`): one flash code copy for
  every slot, its writable data at a fixed VRAM VA (`0x6F000000`–
  `0x6FEFFFFF`) mapped privately per process (`docs/libraries.md`, `PIC.md`
  section 8.8). One that imports from the app (a callback) is linked with
  that app. A cycle of libraries is linked as one unit.
- **Running:** the libraries' constructors run before the app's, a library
  after those it imports from; destructors in reverse at exit. C++
  exceptions cross libraries on both ISAs.
- **newlib:** `libc-arm.lib` and `libc-riscv.lib` are all of newlib-nano's
  libc, with system calls on libunix's API: an app built with crt0 and
  libgcc only gets `printf`, `fopen`, `strtod` and the rest from them.
- **Shell:** `lib ls` lists the files and what is linked per slot;
  `lib rm` drops a library with what was linked against it.

The fixtures (`tests/rp2350-unix-mixt/libs/`): a cycle (`c1`, `c2`,
`cpp3`), exceptions thrown in one library and caught in another (`cppeh`,
`ehx`), a per-slot library shared by two apps (`shp`, used by `sa` and
`sb`), fixed-VA globally shared libraries (`shc`, used by `sb`, `cb` and
`shx`, and `cppsh`), one that calls back into its app (`cbk`), libm (`m-arm.lib`,
`m-riscv.lib`) and newlib. Details: `docs/libraries.md`.

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (`lib_scan`, `app_link`, `unit_get`, `cache_build`, `cache_lookup`, `lib_hdr_t`, `cmd_lib`)
- SCL `load_split_set_no_init` / `load_split_set_stream_no_init` (patch 0007; `build/xpacks/@dan-maio/SCL-shared-new`)
- `tests/rp2350-unix-mixt/libs/` (`Makefile`, the fixtures, `libc/sys.c`)
- `docs/libraries.md`

*Explanation: A library is just more relocatable code. When an app starts, the OS looks at the names the app needs but nobody has given it, finds the library files that define them, and links them. Ordinary shared libraries are linked once per process slot and kept in flash, so the next app in that slot only has to copy their initial variables. A self-contained library carrying the `.unix_share` marker is linked once globally for all slots with fixed flash code and fixed virtual data addresses; each process maps private copy-on-write data pages at those addresses, so the shared code needs no PIC/GOT but each writable-data access traps in the SMMU. A library that calls back into one app must be linked with that app, since its code needs that app's addresses.*

Libraries remain tied to the normal cached and in-SRAM app paths: paged
(`UNIX_CODE_PAGED`) apps are currently single-module and reject `.lib`
imports, and overlay images are self-contained read-only code/rodata with
no imports. Extending page manifests/paging to library modules (preserving
per-slot, fixed-VA `.unix_share` and per-process CoW placement) is future
work; until then full library/newlib support continues unchanged for every
non-paged app. See `docs/libraries.md` for the code-VMEM/library boundary.

*Explanation: Library placement and page-level code manifests solve
different problems today: libraries need cross-module relocation, shared
globals and constructors, while paged apps need page-aligned code and
per-page CRC backing. Keeping the initial paged implementation
single-module avoids mixing two complex relocation/backing lifecycles;
the normal paths retain complete library support.*

## 6.7 Building and Running Paged and Overlay Apps

The `tests/rp2350-unix-mixt/paged/` directory is the reference build for the
code-treatment layer. Its `app_elf_paged.ld` uses the partial-link model of
`app_elf.ld` with 4 KB function alignment (`SUBALIGN(4096)`, built with
`-O2 -falign-functions=4096`) and a kept `.rodata.paged_align` so `.rodata`
starts on a fresh page. `paged.c` defines `app_entry` directly and uses the
`unix_api_t` table; `paged_main.c` is a normal libunix/crt0 app in the same
layout; `overlay_main.c` reserves `overlay_pages = 8` and calls
`sys_overlay_load("paged-ovl-a-arm.elf")` / `b` while checking results;
`overlay_a.c`/`overlay_b.c` are read-only overlay images with page-aligned
helpers and an `.rodata` tag.

```sh
make -C tests/rp2350-unix-mixt/paged all
P="$(pwd)/tests/rp2350-unix-mixt/paged"
./shell.sh --root arm --test \
  --app "$P/paged-arm.elf" --app "$P/paged-riscv.elf" \
  --app "$P/paged-main-arm.elf" --app "$P/paged-main-riscv.elf" \
  --app "$P/paged-overlay-arm.elf" --app "$P/paged-overlay-riscv.elf" \
  --app "$P/paged-ovl-a-arm.elf" --app "$P/paged-ovl-b-arm.elf" \
  --app "$P/paged-ovl-a-riscv.elf" --app "$P/paged-ovl-b-riscv.elf"
# repeat with --root riscv; use --board weact-rp2350 for WeAct
```

With `code_arena_kb = 512` the arena has 128 pages, so all ten fixtures fit
directly; the same sources exceed the 16-page no-PSRAM arena to prove
beyond-arena switching. Manual diagnostics: `codetest` probes
allocate/fault/page-in/free; `code info`, `code stats`, `code limit 4`,
`code evict <pid> [page]`, `code reset`, `free` and `flash check` inspect or
exercise spans, page states, evictions, timings and CRC manifests. Persistent
Flash entries from the same build/root are reused after reboot; stale or
incompatible entries are dropped at boot.

Expected with all ten fixtures: `mux.py --test` 19/19, `test-shell.py`
54/54 (52/52 with only the four base paged fixtures), RISC-V boot self-test
351 pass / 0 fail / 4 skipped (ARM four-fixture 348 / 0 / 1; arena-off
RISC-V 321 / 0 / 4). Host core test: `make -C tests/code-vmem test` = 191
checks / 0 failed. Build rules for app authors are in `docs/new_app.md`
§7.3/§14; the plain-English explanation is
`docs/code_vmem_plain_english.md`.

*Codebase involved:*

- `tests/rp2350-unix-mixt/paged/` (sources, linker script, Makefile)
- `README.md` §7.5.1, `docs/new_app.md`, `docs/code_vmem_plain_english.md`
- `tests/rp2350-unix-lite/main.cpp` (`cmd_codetest`, `cmd_code`, `paged_overlay_load`)
- `tlb_smmu/code_vmem.c`, `tests/code-vmem/`

*Explanation: The fixtures are deliberately small and page-separated so the complete paged/overlay lifecycle can run in the boot/shell test suites. Host testing covers state-machine and remap edge cases without hardware; board tests verify real cache maintenance, Flash writes, guest RPC park/resume, CRC validation, LRU refill and cleanup. The arena/gates are opt-in so ordinary Flash-XIP apps remain unaffected.*

# 7. Performance Optimizations & Measured Impact

Every major bottleneck between the initial single-tier prototype and the final
`hetero-mixt` build was measured on the Waveshare RP2350-PiZero (250 MHz) and
optimized step by step:

*Codebase involved:*

- `mmu/docs/SOFTWARE-MMU.md` (earlier design/benchmarks)
- `mmu/docs/TLB-SMMU.md`
- `docs/TLB-SMMU-MIXT.md`
- benchmark code: `tests/rp2350-unix-lite/main.cpp` `sdbench`/self-test (and `mmu/bench/rp2350-pizero/` in the wider tree)

*Explanation: The table records before/after measurements of concrete changes, showing the performance path from an early prototype to the current design.*

| Optimization | Before → Final Measured | Impact |
|------------------------------|-----------------------------------|-----------------------------------|
| **32-entry ASID Soft-TLB + PSRAM L2 pool + zero-IPI shootdown** | `4.52 µs` (1-entry), 64 KB SRAM flat PT → **`2.12 µs` hit**, `0 B` SRAM for L2 | **2.13×** faster hit; full 256 MB window |
| **Unpinned µOS++ SMP wake placement** (`AFF=0+1`) | `5/25` steps on Core 1 → **`23/25` steps** on Core 1 | True dual-core utilization |
| **Bulk VRAM copy (`vread`/`vwrite`) + Arm hw FPU** | 1 fault trap per `float` → 1 page lookup per 4 KB tile/row | Orders of magnitude fewer traps |
| **Code-VMEM demand paging (512 KB PSRAM arena)** | stream-link + per-page CRC first run; trap-stub page-in from Flash → 4 KB SRAM staging → cached PSRAM arena | board all-ten-fixture runs: ARM ~242 page-ins, ~1.47 ms avg / ~8.5 ms max, 18 evictions; RISC-V ~226 page-ins, ~1.44 ms avg / ~9.0 ms max, 18 evictions, 0 failures; fixed pages resident, RX pages full speed once loaded |
| **2-tier swap (`TLB_SWAP_TIERED`: 6.5 MB PSRAM + 1 GB SD)** | ~40 s boot, minutes/solver → **~6 s boot**, `0` SD wear `<= 6.5 MB` | **6.5×** faster boot |
| **Auto-tuned 125 MHz QMI PSRAM + 32-bit DMA CH0** | ARM `199/258 µs` → **`71/89 µs` (`56.3 / 44.9 MB/s`)**; RV32 `271/358 µs` → **`74/92 µs` (`54.1 / 43.5 MB/s`)** | **2.8–2.9×** ARM / **3.7–3.9×** RV32 (**36×** vs 25 MHz SD) |
| **1000×1000 float solvers (`mat-arm` / `mat-riscv`)** | `33.7 s` / `15.2 s` (@ 62.5 MHz) → **`23.63 s` / `13.44 s`** (@ 125 MHz DMA) | **-30%** (`mat-arm`), `0` SD wear |
| **microSD `SPI1` 41.66 MHz (default) & opt-in `PIO0` 4-bit SDIO** | `2.23 MB/s` rd (@ 25 MHz SPI1) → **`3.44 MB/s`** SPI1 / **`4.93 MB/s`** PIO-SDIO | **1.54×** default / **2.21×** opt-in SDIO |
| **XV-Link `9600 → 115200` baud bounce + 2 s pause + auto-detect** | 1 KB CDC ring lag on fast 6 s boots → **0-byte lag** on `--mux` / `--pty` / plain | Reliable every flash & attach |
| **32-entry ASID Soft-TLB + PSRAM L2 pool + zero-IPI shootdown** | `4.52 µs` (1-entry), 64 KB SRAM flat PT → **`2.12 µs` hit**, `0 B` SRAM for L2 | **2.13×** faster hit; full 256 MB window |

*Codebase involved:*

- `tlb_lookup_l`/`tlb_insert_l`/`tlb_shootdown_page_l` in `tlb_core.c`
- `tlb_internal.h` TLB structs
- L2 pool/bitmap in `tlb_core.c`
- timings in docs

*Explanation: Replacing a one-entry cache/flat table with the 32-entry ASID TLB and PSRAM L2 tables roughly halved hit time while freeing SRAM for the full window.*

*Codebase involved:*

- µOS++ SMP ports `rp2350_uos_smp.cpp`
- `rp2350_uos_smp_rv.cpp`
- `uos_smp.h`
- `OS_USE_SMP_SCHEDULER=1` in `CMakeLists.txt`
- workload `apps/smpapp.c`/`apps_rv/smpapp_rv.c`

*Explanation: Allowing woken threads to be placed on whichever core is idle, instead of mostly staying on Core 0, distributes work across both cores.*

*Codebase involved:*

- `vread`/`vwrite` in `unix_abi.h`/`main.cpp`
- solver use in `mat_arm.c`/`mat_rv.c`
- FPU enable in `arm_entry.S`/startup and compile flags in `cmake/board-rp2350-arm.cmake`

*Explanation: Copying blocks in syscalls avoids a fault per element, and Arm hardware FPU speeds floating-point math dramatically.*

*Codebase involved:*

- `backend_tiered.c`
- `uos_smp.h` (`TLB_SWAP_TIERED`)
- `tlb_core.c` swap allocation
- `backend_memory.c`/`backend_sdcard.cpp`
- configuration in `CMakeLists.txt`/`main.cpp`

*Explanation: Putting the hot swap tier in PSRAM and using SD only for overflow drastically cuts boot and solver time and avoids SD writes for workloads that fit the PSRAM tier.*

*Codebase involved:*

- `backend_memory.c` (QMI divider/RX delay tuning, DMA CH0 register setup and transfer)
- board PSRAM init in the µOS++ board `psram.cpp`
- benchmarks via `main.cpp` `sdbench`/self-test

*Explanation: Raising PSRAM to 125 MHz and moving 4 KB page copies to DMA cut per-page copy time substantially on both ISAs.*

*Codebase involved:*

- `tests/rp2350-unix-mixt/solver/mat_arm.c`/`mat_rv.c`/`mat_common.h`
- `tlb_core.c`
- `backend_memory.c`
- `unix_abi.h` `vread`/`vwrite`

*Explanation: Faster PSRAM/DMA and bulk copy reduce the solver runtime while staying within PSRAM so no SD swap traffic occurs.*

*Codebase involved:*

- `backend_sdcard.cpp` (SPI1 clock divider/FIFO read loop)
- `backend_sdio_pio.cpp` (PIO0 state machine, 4-lane CRC16)
- CMake options `SD_SPI_MHZ`/`SD_PIO_SDIO`
- `shell.sh --sdio/--sd-mhz`

*Explanation: Increasing SPI clock and adding a four-bit PIO SDIO driver raise cold-swap read throughput.*

*Codebase involved:*

- `mux.py`
- `term.py`
- `xfer.py` open/bounce logic
- `main.cpp` interactive pause
- `shell.sh` probe auto-detection

*Explanation: Forcing a line-coding reset and delaying firmware output avoids host-side serial ring desynchronization on fast boots, making attachment reliable.*

**Engineering notes from hardware testing:**

- **Why `SPI1` 41.66 MHz is default (with `--sdio` opt-in):** for any workload
  that fits the PSRAM tier (boot, `mat-arm`, `mat-riscv`, normal apps), 100% of swap stays in the
  **56 MB/s** PSRAM tier so SD speed makes no difference; for a bigger cold
  spill, 41.66 MHz SPI1 delivers `3.44 MB/s` reads with zero power-cycle
  quirks, while `--sdio` remains available whenever `4.93 MB/s` cold SD reads
  are wanted.

*Codebase involved:*

- swap tiering in `tlb_core.c`/`backend_tiered.c`
- `backend_sdcard.cpp`
- `backend_sdio_pio.cpp`
- build/runtime defaults in `CMakeLists.txt` and `shell.sh`

*Explanation: Since most workloads fit in PSRAM swap, the SD driver’s speed rarely matters; SPI1 is chosen for robustness, and faster SDIO remains an option for heavy cold-swap workloads.*

- **Why SPI1 DMA was not kept:** we benchmarked RP2350 DMA on `SPI1` 41.66 MHz
  and measured `1,163 µs` vs `1,164 µs` read — the hand-tuned pipelined PL022
  FIFO loop already saturates the SPI bus without RX-DREQ overrun risk.

*Codebase involved:*

- `backend_sdcard.cpp` PL022 FIFO transfer path
- benchmark history in `docs/TLB-SMMU-MIXT.md`/`mmu/docs/RP2350-PIZERO-SDSWAP.md`

*Explanation: DMA gave no speed benefit over the existing tight polling FIFO loop for SPI reads and added complexity/risk, so it was dropped for SPI1.*

- **What remains if pushing even further later:** adding DMA + table-driven
  4-lane CRC-16 to `backend_sdio_pio.cpp` (expected `~9–11 MB/s` cold SDIO
  reads) and background LRU cold-demotion from PSRAM to SD for working
  sets bigger than the PSRAM tier.

*Codebase involved:*

- current PIO SDIO driver `src/backends/backend_sdio_pio.cpp`
- swap/LRU logic `src/tlb_core.c`
- tiered backend `src/backends/backend_tiered.c`

*Codebase involved:*

- `tlb_smmu/code_vmem.c`, `tlb_smmu/include/tlb_smmu/code_vmem.h`
- `tests/rp2350-unix-lite/main.cpp` (`code_vm_read_page`, `code_vm_install_page`, `code_vm_verify_page`, `code_handle_fault_pc`, `cmd_codetest`, `cmd_code`)
- `tests/rp2350-unix-mixt/paged/`, `tests/code-vmem/`

*Explanation: Code-VMEM trades 512 KB of PSRAM swap capacity plus 8 KB rounded metadata (and 4 KB of SRAM staging in the shared arena) for a bounded executable working set with per-page integrity and eviction. First exec of a new paged app stream-links/writes its persistent Flash extent; later runs reuse it and only fault in executed RX pages, with fixed `.rodata` pages pinned. Measured page-ins include Flash/PSRAM copy, CRC verification, cache clean/invalidate and install; resident code then runs from cached PSRAM at full speed. Ordinary Flash-XIP apps remain the default when this trade-off is unnecessary.*

*Explanation: Possible future work is to offload and accelerate the PIO SDIO driver’s data/CRC path and proactively move cold pages from PSRAM to SD in the background so the fast tier stays available.*

# 8. Further Reading in `docs/`

| Document | Focus |
|-------------------------|---------------------------------------------------------------------------|
| `mmu/docs/SOFTWARE-MMU.md` | Original Cortex-M33 fault-trap SMMU design, instruction decoder, and single-tier benchmarks |
| `mmu/docs/TLB-SMMU.md` | Full `libtlb_smmu` architecture: 2-level tables, 32-entry ASID Soft-TLB, POSIX VM/SHM API, SMP shootdown, and branch roadmap |
| `docs/TLB-SMMU-MIXT.md` | Complete plain-English handbook for `RP2350-UnixMixt`: ARM/RISC-V roots, `mux.py`, XV-Link probe notes, storage benchmarks, OpenOCD scripts, and writing apps |
| `mmu/docs/RP2350-PIZERO-SDSWAP.md` | microSD MBR Partition 1 (FAT32) + Partition 2 (1 GB swap) formatting and hardware wiring |
| `docs/new_app.md` | Writing, building and pushing an app: rules, `UNIX_APP_NEEDS` v2, the flash code cache, data files and paged/overlay build path (§7.3) |
| `docs/code_vmem_plain_english.md` | Plain-English explanation of code treatment: Flash XIP vs paged/overlays, the 512 KB PSRAM workbench, CRC safety, eviction, guest sharing, fixtures/tests |
| `docs/libraries.md` | Libraries: building them, finding and sharing them per slot, newlib, the fixtures |
| `docs/cpp_apps_design.md` | The C++ runtime of apps on both roots and in the guest supervisors |
| `docs/elf_combinations.md` | Every app/root combination (native, guest, C, C++) and what it needs |
| `docs/psram_flash_apps_design.md` | Design record: apps in PSRAM, the flash code cache, the SRAM pool |
| `code-vmem-smmu.md` | Analysis/design and implementation status (§11) for the code-VMEM arena: portable `tlb_smmu/code_vmem.c` core/state machine, host test `tests/code-vmem/`, `code_arena_kb`, `codetest`/`code`, the Flash-backed persistent `UNIX_CODE_PAGED` native/guest path/fixtures (`tests/rp2350-unix-mixt/paged/`: `paged.c`, normal libunix `paged_main.c`, CRC manifests, eviction/refill, `RV_RPC_CODE_FAULT`), Level-2A overlays (`UNIX_CODE_OVERLAY`, `.overlay_pages`, `sys_overlay_load`, `RV_RPC_OVERLAY_LOAD`, A/B/A fixtures), and dynamic process admission (§3.1.3.1) |

*Codebase involved:*

- `mmu/smmu/` in the wider tree (older library: `src/smmu-core.c`, `smmu-emulate.c`, `smmu-mpu.c`; not part of this project)
- `tlb_smmu/src/tlb_emulate.c`
- `mmu/docs/SOFTWARE-MMU.md`

*Explanation: This is the earlier design document for the first Arm-only software MMU, explaining the trap approach, decoder, and baseline performance before the newer TLB/smp/heterogeneous features.*

*Codebase involved:*

- `tlb_smmu/src/`
- `tlb_smmu/include/tlb_smmu/`
- `mmu/docs/TLB-SMMU.md`

*Explanation: This is the reference manual for the current software-MMU library and its background-memory, TLB, API, and SMP coherency design.*

*Codebase involved:*

- `shell.sh`, `tests/rp2350-unix-mixt/` (`mux.py`, `term.py`, `xfer.py`, `root-rv/`, `arm_sup/`, `shared/`, `solver/`)
- `tests/rp2350-unix-lite/`
- `docs/TLB-SMMU-MIXT.md`

*Explanation: This is the user/developer handbook for the dual-root OS, host tools, storage tuning, flashing workflow, and app development.*

*Codebase involved:*

- see docs and tlb_smmu/

*Explanation: This document covers preparing the two-partition SD card layout and the PiZero board wiring/pinout for SD and PSRAM. Codebase/scripts: `scripts/format-sdcard.sh`, `tlb_smmu/src/backends/backend_sdcard.cpp`/`backend_sdio_pio.cpp`, `tests/rp2350-unix-lite/fat32.cpp`; `mmu/docs/RP2350-PIZERO-SDSWAP.md`.*

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp`, `tests/rp2350-unix-lite/unix_abi.h`
- `tests/rp2350-unix-mixt/paged/`, `tests/code-vmem/`
- `README.md` §7.5.1

*Explanation: This plain-English guide walks through the normal Flash-XIP code path, the paged/overlay workbench, eviction and CRC checks, guest sharing, the app-build/fixture workflow and the exact board test commands. It is the best starting point for non-implementation readers, while the design/status details remain in `code-vmem-smmu.md` and Section 2.8 of this abstract.*

*Codebase involved:*

- `code-vmem-smmu.md`
- `tlb_smmu/code_vmem.c`, `tlb_smmu/include/tlb_smmu/code_vmem.h`
- `tests/code-vmem/`
- `tests/rp2350-unix-lite/main.cpp`, `tlb_smmu/src/tlb_emulate_rv.c`, `tlb_smmu/src/tlb_mpu.c`, `cmake/os-config.cmake`, `tests/rp2350-unix-mixt/paged/`

*Explanation: This analysis/design document explains what code paging can and cannot do on the RP2350, the recommended executable code arena with trap-stub demand paging, the opt-in `code_arena_kb` layout, the portable `code_vmem.c` core and host test, the runtime hooks and `codetest` probe, the Flash-backed persistent `UNIX_CODE_PAGED` native path and fixtures (`paged.c`, normal libunix `paged_main.c`), SRAM staging and the PSRAM fallback, Level-2A overlays (`UNIX_CODE_OVERLAY`, `.overlay_pages`, `sys_overlay_load`, `RV_RPC_OVERLAY_LOAD`, A/B/A fixtures), and the implemented dynamic process admission; §11 records implementation status and remaining limits.*

# 9. Glossary

- **`ARCHSEL`:** RP2350 register (`0x40120158`) that chooses whether each of the two CPU sockets boots as Arm Cortex-M33 (`0`) or Hazard3 RISC-V (`1`) at its next reset; live state is read from `ARCHSEL_STATUS` (`0x4012015C`).

*Codebase involved:*

- `main.cpp` (`kOtpArchsel`, `ARCHSEL_NATIVE`/`ARCHSEL_GUEST`, status reads)
- `shell.sh` OpenOCD writes
- docs

*Explanation: This hardware register controls the ISA each core boots into on reset; a status register reports the current selection.*

- **ASID (Address Space ID):** A 16-bit tag identifying a process's private virtual address space (`0` = global kernel/SHM, `1..65535` = private app). Lets both cores keep cached TLB entries across context switches without flushing.

*Codebase involved:*

- `tlb_space_t.asid`, address-space lifecycle APIs — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- `G.next_asid` — `tlb_smmu/src/tlb_core.c`
- global SHM ASID 0 — `tlb_smmu/src/tlb_shm.c`

*Explanation: An ASID is like a process label included in TLB tags and page-table ownership, so cached translations for one process cannot be mistaken for another after a thread switch.*

- **Clock-LRU:** The page-replacement algorithm that picks which of the arena's SRAM frames (up to 96 ARM / 85 RISC-V at current `code_arena_kb = 512`, or 97 / 86 with arena off, when the process pool is empty; 16-frame floor) to evict to swap when all available frames are full, scanning frames in a ring and giving recently accessed pages a "second chance."

*Codebase involved:*

- `clock_hand`, frame metadata, eviction loop — `tlb_smmu/src/tlb_core.c` (state in `tlb_smmu/src/tlb_internal.h`)
- `TLB_PTE_ACCESSED`, `TLB_PTE_DIRTY` — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`

*Explanation: Pages have a referenced/accessed bit; the clock hand sweeps the frames the TLB holds, clearing bits and skipping recently used pages until it finds an unreferenced victim to evict.*

- **CMSIS-DAP / XV-Link:** The USB debug probe (`0416:5951`) providing both SWD flashing/debugging and a USB-to-UART serial bridge (`/dev/ttyACMx`).

*Codebase involved:*

- `shell.sh` probe VID/PID and OpenOCD config
- host tools enumeration/auto-detect
- docs

*Explanation: One USB device provides both the debug interface OpenOCD uses and a virtual COM port for shell/terminal traffic.*

- **DMA (Direct Memory Access):** RP2350 hardware engine (`0x50000000`) that copies blocks of memory without CPU loops. Channel 0 copies 4 KB swap pages between SRAM and 125 MHz PSRAM at up to 56 MB/s.

*Codebase involved:*

- `src/backends/backend_memory.c` (DMA CH0 registers, transfer and completion polling)
- `backend_tiered.c`

*Explanation: The DMA controller performs memory-to-memory page transfers in hardware so the CPU can avoid byte/word copy loops, speeding PSRAM swap.*

- **FAT32 (Partition 1):** Standard file-system partition on the microSD card storing the seeded `.ELF` apps, user files, and logs (`ls`, `cat`, `write`, `rm`, `--push`, `--pull`).

*Codebase involved:*

- `tests/rp2350-unix-lite/fat32.cpp`/`fat32.h`
- shell file commands and `rx`/`tx` in `main.cpp`
- host `xfer.py`/`shell.sh`
- partition layout in `backend_sdcard.cpp`/`backend_sdio_pio.cpp`

*Explanation: This is the ordinary filesystem partition where applications and user files live, separate from raw swap storage.*

- **Guest Supervisor:** A small resident monitor (`rv_sup.bin`, 5,796 B, or `arm_sup.bin`, 19,144 B with the C++ runtime of ARM guests) loaded into top SRAM when Core 1 switches to the opposite ISA; it runs guest apps cooperatively and forwards their syscalls and VRAM traps through the shared `0x2007F000` mailbox.

*Codebase involved:*

- `tests/rp2350-unix-lite/rv_sup/` (`rv_sup.c`, `rv_entry.S`, `rv_sup.ld`, `rv_bridge.h`)
- `tests/rp2350-unix-mixt/arm_sup/` (`arm_sup.c`, `arm_entry.S`, `arm_sup.ld`)
- `shared/guest_bridge.h`
- host proxy in `main.cpp`

*Explanation: The guest supervisor is minimal firmware for the “other” ISA running on Core 1. It schedules guest apps, traps their virtual-memory accesses, and asks the host core’s OS to perform syscalls and page operations via shared-memory RPC.*

- **ISA (Instruction Set Architecture):** The machine-language "vocabulary" a CPU understands (its instructions, registers, and binary encoding). The RP2350 supports two different ISAs on the same silicon: **Arm Thumb-2** (Cortex-M33) and **RISC-V RV32** (Hazard3).

*Codebase involved:*

- Arm sources `apps/`
- `arm_sup/`
- `rp2350_uos_smp.cpp` vs RISC-V `apps_rv/`
- `rv_sup/`
- `rp2350_uos_smp_rv.cpp`
- toolchains: `cmake/toolchains/`, `CMakePresets.json`

*Explanation: ISA means which instruction encodings a core can execute. RP2350 hardware can be configured per core as Arm or RISC-V, which is why apps are built with the matching compiler/linker.*

- **L1 / L2 Page Tables:** Two-level virtual-to-physical translation hierarchy: a 1 KB L1 directory per space points to 2 KB L2 tables (allocated lazily on first touch in PSRAM, `0 B` SRAM overhead), each mapping 1 MB (256 × 4 KB pages).

*Codebase involved:*

- `tlb_space_t.l1[]`, `tlb_l2_table_t`, `tlb_pte_t` — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- L2 pool/bitmap and page-table lookup — `tlb_smmu/src/tlb_core.c`
- `l1_valid` bookkeeping — `tlb_smmu/src/tlb_core.c` (field in `tlb_smmu.h` type)

*Explanation: L1 stores pointers for 256 MB in 1 MB chunks; the L2 table for a chunk holds 256 8-byte PTEs for its 1 MB. L2 tables are created only when a page in that chunk is touched and come from PSRAM.*

- **MMU / SMMU:** Memory Management Unit / Software MMU. Because RP2350 lacks a hardware MMU, `libtlb_smmu` emulates one in software by trapping accesses to `0x60000000`–`0x6FFFFFFF` and translating them in software.

*Codebase involved:*

- `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- `src/tlb_core.c`
- `tlb_emulate.c`/`tlb_emulate_rv.c`
- `tlb_mpu.c`/`tlb_pmp_rv.c`
- `tlb_fault_m33.S`
- older `smmu/` library

*Explanation: A normal MMU maps addresses in hardware; here the “SMMU” (software MMU) implements translation, permissions, paging, and caching through trap handlers and data structures in software.*

- **MPU / PMP:** Hardware memory-protection units on Arm Cortex-M33 (MPU) and Hazard3 RISC-V (locked M-mode PMP), used here as an invisible "tripwire" that traps every access inside the 256 MB virtual window.

*Codebase involved:*

- `src/tlb_mpu.c` (Arm PMSAv8 MPU setup)
- `src/tlb_pmp_rv.c` (RISC-V PMP entries)
- guest copies in `arm_sup.c`/`rv_sup.c`
- fault assembly `tlb_fault_m33.S`

*Explanation: Both ISAs have protection hardware that can block ranges. The software MMU deliberately blocks the whole virtual window so any access generates a fault into its handler, which performs the real emulated access.*

- **`mux` / `RS` & `US`:** Framed serial multiplexing mode (`mux on`) wrapping per-app terminal traffic in ASCII Record Separator (`0x1E`) and Unit Separator (`0x1F`) bytes so up to 8 app windows plus the root shell share one 115200 UART line cleanly.

*Codebase involved:*

- framing/mux code in `main.cpp`
- host `mux.py`/`term.py`
- shell `mux on|off` command

*Explanation: Control bytes delimit each channel’s output and input on the single UART, letting the host split one serial stream into separate terminal panes.*

- **`NOLOAD` / `.vram_bss`:** Linker-script section attribute placing multi-megabyte zero-initialized globals in the `0x60000000` virtual window without writing megabytes of zeroes into Flash or SRAM.

*Codebase involved:*

- `.vram_bss (NOLOAD) > VRAM` — `tests/rp2350-unix-lite/unix.ld`, `tests/rp2350-unix-mixt/root-rv/unix_rv.ld`
- `TLB_VRAM_BSS` macros — `tlb_smmu/include/tlb_smmu/uos_smp.h` / app-linker headers
- `tlb_uos_smp_init()` registration — `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp`
- `vtest` — `tests/rp2350-unix-lite/main.cpp`

*Explanation: `NOLOAD` tells the linker/binary format not to store section contents in the image; the OS treats the address range as anonymous zero pages mapped on demand.*

- **OpenOCD & `RESCUE`:** Host flashing/debugging tool talking SWD through the probe. Passing `set RESCUE 1` triggers RP2350's hardware rescue reset so Arm debug ports are reachable even after running a RISC-V image.

*Codebase involved:*

- `shell.sh` OpenOCD commands (`set RESCUE 1`, `mww` ARCHSEL/PROC1, `program`, `reset run`)
- `mmu/tlb_smmu/tests/rp2350-unix-lite/run.sh` (wider tree) semihosting flow

*Explanation: OpenOCD programs/verifies Flash and can inspect the target over SWD. The rescue reset makes the chip halt in boot ROM before firmware can switch architectures, restoring debug access.*

- **ET_REL (relocatable ELF object):** What `gcc -r` produces: sections, symbols and relocations, not yet at a fixed address. Every app is one; the OS places it (PSRAM app area or flash code cache, SRAM pool) and fixes its addresses at `exec`.

*Codebase involved:*

- `-r` in `tests/rp2350-unix-mixt/elf-app.mk` and `cmake/guest-apps.cmake`
- the loader: `elf_load` in `main.cpp`, SCL `scl::reloc`

*Explanation: A relocatable object lists every place in it that holds an address. The loader writes the real address there once it knows where the app sits, so the same file runs in any slot.*

- **PIO 4-bit SDIO:** Opt-in RP2350 `PIO0` (`GPIOBASE=16`) driver (`--sdio`) driving all 4 microSD data lines (`DAT0..3`) in parallel at up to 41.66 MHz (`4.93 MB/s` read); requires one board power cycle when switching from SPI mode.

*Codebase involved:*

- `src/backends/backend_sdio_pio.cpp` (PIO0 program, pin mapping, CRC16, CMD/DAT handling)
- `shell.sh --sdio`
- CMake option `SD_PIO_SDIO`
- docs `mmu/docs/RP2350-PIZERO-SDSWAP.md`

*Explanation: The optional SD driver uses the RP2350 programmable I/O block to clock four data bits at once instead of SPI’s single data line, raising throughput. It is opt-in and may need a power cycle when changing modes.*

- **POSIX `mmap` / `shm`:** Unix-style virtual-memory API (`tlb_mmap`, `tlb_vmalloc`, `tlb_shm_open`) giving processes isolated 255 MB mappings plus a 1 MB named shared-memory region at `0x6FF00000` coherent across Arm and RISC-V.

*Codebase involved:*

- `tlb_smmu/include/tlb_smmu/posix.h`
- `src/tlb_vma.c`
- `src/tlb_shm.c`
- `src/tlb_core.c`
- app syscall wrappers in `unix_abi.h`/`main.cpp`

*Explanation: The library exposes familiar memory-mapping and named shared-memory calls so processes get private isolated address spaces and a common coherent IPC region across both ISAs.*

- **PSRAM & QMI:** External 8 MB Quad-SPI pseudo-static RAM (APS6404 on GP47) driven by RP2350's QMI controller (`M1`), auto-tuned at boot to 125 MHz for L2 page tables (512 KB), the app area, the library windows, the 1 MB app heap area (ARM) and the fast swap tier (5.5 MB ARM, 6.5 MB RISC-V, with `code_arena_kb = 0` (arena off); an opt-in code arena + reserved 4 KB PSRAM staging slot/16 B-per-page metadata is inserted before swap and reduces it (active page-in staging is a 4 KB SRAM buffer)).

*Codebase involved:*

- board PSRAM init (µOS++ board `psram.cpp`)
- `src/backends/backend_memory.c` QMI configuration and PSRAM backend
- pool/swap sizing in `tlb_core.c`/`uos_smp.h`
- docs

*Explanation: The board’s external PSRAM is accessed through the QSPI memory interface. At boot the firmware tunes its clock/delays; that PSRAM stores the L2 page-table pool, the app code area, the library windows, the apps' heap area (ARM) and the swap area.*

- **PTE (Page Table Entry):** An 8-byte record inside an L2 page table storing a 4 KB page's permissions, state (unmapped, resident in SRAM frame, or paged out to a swap slot), and backing location.

*Codebase involved:*

- `tlb_pte_t` and `TLB_PTE_*` flags — `tlb_smmu/include/tlb_smmu/tlb_smmu.h`
- interpretation/update — `tlb_smmu/src/tlb_core.c`, `tlb_smmu/src/tlb_vma.c`

*Explanation: Each page has a compact descriptor saying whether it is valid/present/swapped, readable/writable/dirty/accessed/CoW, and either which SRAM frame or which swap slot holds it.*

- **PTY (Pseudo-Terminal):** A virtual Linux terminal device (`/tmp/rp2350-root`, `/tmp/rp2350-tty1..N`) created by `mux.py --pty` so standard Linux terminal programs (`screen`, `tio`, `cat`) can attach to individual RP2350 apps.

*Codebase involved:*

- `tests/rp2350-unix-mixt/mux.py` (PTY mode/device creation and forwarding)
- `shell.sh --pty`
- `term.py`
- board framing in `main.cpp`

*Explanation: The host tool creates Linux pseudo-terminal nodes and bridges them to individual multiplexed serial channels, letting normal terminal software see each board app as a local terminal.*

- **`SET_LINE_CODING`:** USB CDC-ACM control request sent when serial baud/framing changes. Bouncing `9600 → 115200` on open forces Linux `cdc_acm` to send it, resetting XV-Link's internal 1 KB UART-RX ring buffer to 0-byte lag.

*Codebase involved:*

- host serial open functions in `mux.py`
- `term.py`
- `xfer.py`
- firmware pause in `main.cpp`
- docs

*Explanation: Changing baud briefly causes the host USB serial driver to send a configuration request to the probe, which resets the probe’s buffered serial receive state so boot output is not misaligned.*

- **SIO Spinlock:** RP2350 hardware atomic lock (`0xD0000100 + 4*n`) shared by both cores across both ISAs: lock 0 = µOS++ scheduler, lock 1 = UART0 console, lock 31 = `libtlb_smmu` page tables & cross-ISA atomics.

*Codebase involved:*

- `tlb_port_lock()`/`tlb_port_unlock()` in `rp2350_uos_smp.cpp`/`rp2350_uos_smp_rv.cpp` and `tlb_smmu/include/tlb_smmu/port.h`
- UART/mux locking and atomic syscall in `main.cpp`
- guest RPC/atomic proxy in supervisors
- SMP RTOS port uses lock 0

*Explanation: SIO spinlocks are hardware mutexes visible to both cores even when they run different ISAs. The project assigns lock 0 to the scheduler, lock 1 to serial framing/output, and lock 31 to page-table/TLB updates and cross-ISA shared-memory atomics.*

- **SMP & Unpinned Threads:** Symmetric Multi-Processing (µOS++ IIIe SMP): one shared ready list served by both cores. Every thread has affinity `0+1` (unpinned) and migrates freely; wake placement dispatches woken threads to idle peer cores via IPI.

*Codebase involved:*

- `rp2350_uos_smp.cpp`
- `rp2350_uos_smp_rv.cpp`
- `uos_smp.h`
- `OS_USE_SMP_SCHEDULER=1` in `CMakeLists.txt`
- test `smpapp.c`/`smpapp_rv.c`
- guest supervisors use cooperative scheduling on the switched core

*Explanation: Both cores share one scheduler and can run any thread. Threads are allowed on either core, and the kernel can send an inter-processor interrupt to wake the other core when work appears.*

- **Soft-TLB & Shootdown:** Per-core 32-entry 2-way SRAM translation cache (`~2.12 µs` hit). On unmap/evict/mprotect, the mutating core clears stale entries directly in both cores' SRAM TLBs under SIO spinlock 31 (**zero-IPI shootdown**).

*Codebase involved:*

- `tlb_set_t`/`tlb_entry_t` in `tlb_internal.h`
- `tlb_lookup_l`/`tlb_insert_l`/`tlb_shootdown_page_l`/`tlb_flush_asid_l` in `tlb_core.c`
- `tlb_munmap`/`tlb_mprotect` in `tlb_vma.c`
- ports lock hooks

*Explanation: The software TLB caches translations in fast SRAM; invalidation is performed by directly editing both cores’ SRAM arrays while holding the common lock, avoiding IPIs.*

- **SPI1:** RP2350 PL022 hardware SPI controller driving microSD at 41.66 MHz (default: `3.44 MB/s` read, zero reset quirks).

*Codebase involved:*

- `src/backends/backend_sdcard.cpp` (PL022 registers, command/data transfer)
- board pin/clock setup
- CMake option `SD_SPI_MHZ` default 42
- `shell.sh` default SPI mode

*Explanation: SPI1 is the built-in serial peripheral used for the default SD driver, chosen for stable operation at the configured bus speed.*

- **SWD (Serial Wire Debug):** Two-wire debug interface (`SWCLK`/`SWDIO`) used by OpenOCD for flashing, semihosting (`run.sh`), and live memory reads (`mdw`).

*Codebase involved:*

- `shell.sh` OpenOCD pipeline
- `mmu/tlb_smmu/tests/rp2350-unix-lite/run.sh` (wider tree) semihosting scripts
- docs

*Explanation: SWD is the physical JTAG-like debug link to the RP2350 used to halt, program/verify Flash, enable semihosting, and inspect registers/memory.*

- **VPN (Virtual Page Number):** Upper bits of a virtual address (`(va - 0x60000000) >> 12`), identifying one 4 KB page inside the 256 MB virtual window (`0..65535`).

*Codebase involved:*

- `tlb_set_index`/`tlb_make_tag` in `tlb_internal.h`
- address split in `tlb_core.c`/`tlb_emulate.c`
- geometry constants in `tlb_smmu.h`

*Explanation: The VPN is the page index within the 256 MB window after dividing by 4 KB; its high 8 bits index L1, low 8 bits index L2/PTE.*

- **`vread` / `vwrite`:** Bulk syscalls copying a whole block (e.g. a 4 KB matrix row/tile) between VRAM and stack in one call, avoiding per-element traps.

*Codebase involved:*

- declarations in `unix_abi.h`
- implementations in `main.cpp` and guest proxies `arm_sup.c`/`rv_sup.c`
- used by solver and app workloads

*Explanation: These syscalls resolve/copy many bytes per call instead of trapping once per accessed element, greatly reducing fault overhead for bulk data movement.*

- **XIP (Execute-In-Place):** Executing code directly from external QSPI Flash (`0x10000000`, via RP2350's XIP cache), keeping SRAM free for frames and apps.

*Codebase involved:*

- `FLASH` code placement in `unix.ld`/`unix_rv.ld`
- hot `libtlb_smmu`/`.psram_ram` in RAM
- XIP/board startup in platform/UOS RISC-V sources

*Explanation: Instead of copying all code to SRAM, the CPU runs code from Flash through a cache, saving precious SRAM for pages and apps; only hot MMU/trap routines are copied to SRAM.*

- **Code-VMEM / code arena:** The opt-in executable demand-paging subsystem (`tlb_smmu/code_vmem.c`) with a fixed physical PSRAM arena (current `code_arena_kb = 512` = 128 pages at `0x11280000` ARM / `0x11180000` RISC-V), dynamic per-owner spans, page descriptors/state machine, trap-stub demand paging, CRC verification, LRU eviction and Level-2A overlay remapping; distinct from the data VRAM/SMMU swap tiers.

*Codebase involved:*

- `tlb_smmu/code_vmem.c`, `tlb_smmu/include/tlb_smmu/code_vmem.h`
- `tests/rp2350-unix-lite/main.cpp` (code manager, fault hooks, `cmd_code`, `cmd_codetest`)
- `cmake/os-config.cmake` (`CODE_ARENA_*`, `PSRAM_SWAP_MB_STR`)
- `tests/code-vmem/`

*Explanation: Code-VMEM gives executable code a managed physical arena and demand-loading path analogous to the data SMMU, but separate from VRAM. The arena is ordinary cached PSRAM outside the VRAM trap window; code pages are stubs until fetched from their Flash backing extent, while fixed pages stay resident and the OS enforces page states, integrity and eviction policy through the portable core.*

- **Trap stub / code page state:** A 4 KB executable page initially filled with the ISA's faulting halfword (`0xDE00` ARM UDF, `0x0000` RISC-V illegal). Descriptor states are `FREE`, `STUBBED`, `LOADING`, `RESIDENT` and `FAULTED`; fixed pages are `PINNED`, RX pages may be evicted back to `STUBBED`.

*Codebase involved:*

- `tlb_smmu/code_vmem.c` (`write_stub_page`, `code_vmem_fault`, `mark_resident`, `evict_page_locked`, `evict_lru`)
- `tests/code-vmem/test_code_vmem.c`

*Explanation: Fetching a stub raises the CPU's instruction-fault exception; `code_vmem_fault()` returns LOADED only after reading/installing/verifying the page, so the handler retries the same PC. BUSY lets another core finish a concurrent load; REAL means the bytes were resident and the fault is a genuine app error; FAULTED fails the app cleanly instead of executing bad code.*

- **Code page CRC-32 manifest:** The per-page checksum table stored at `page_crc_off` in a paged app/overlay Flash extent (`page_crc_count = span_pages`), checked on every Flash page-in and by `flash check`.

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (`code_vm_read_page`, `flash_check`, paged extent creation)
- `tlb_smmu/code_vmem.c` (`code_vmem_crc32`)

*Explanation: The clean backing for a paged app is its persistent Flash extent, so corruption between write and refill is detected before any page is installed. Fixed pages are verified too and `flash check` audits every manifest.

- **`UNIX_CODE_PAGED` / `UNIX_CODE_OVERLAY` / `.overlay_pages`:** ABI v2 `.unix_needs` flags/field selecting the code arena, marking read-only overlay images, and reserving trailing pages of a paged app's span for an overlay window; direct `exec` of an overlay image is rejected.

*Codebase involved:*

- `tests/rp2350-unix-lite/unix_abi.h` (v2 `unix_needs_t`)
- `tests/rp2350-unix-lite/libunix/unix.h` (`UNIX_APP_NEEDS`)
- `tests/rp2350-unix-lite/main.cpp` (`elf_needs`, `proc_spawn_inner` overlay check)

*Explanation: The app's needs record chooses code placement at load time. A paged main app reserves the trailing window; an overlay image declares itself self-contained read-only code/rodata and must be loaded by its parent through `sys_overlay_load()`, not executed as a standalone app.*

- **Level-2A overlay window / `sys_overlay_load()`:** A fixed trailing page range in a paged app's arena span remapped to a new read-only overlay image. `sys_overlay_load(name)` (guest RPC `RV_RPC_OVERLAY_LOAD = 31`) links or reuses an overlay Flash entry (`overlay = 1`, per-page CRCs), calls `code_vmem_remap_pages()`, pins fixed pages and returns `overlay_entry`; old overlay pointers become invalid.

*Codebase involved:*

- `tests/rp2350-unix-lite/main.cpp` (`paged_overlay_load`, `code_vmem_remap_pages` call, overlay Flash entries, active-extent protection)
- `tests/rp2350-unix-lite/rv_sup/rv_sup.c`, `tests/rp2350-unix-mixt/arm_sup/arm_sup.c` (guest overlay RPC, `sup_halt_req` park)
- `tests/rp2350-unix-mixt/paged/` (overlay fixtures)

*Explanation: Base + one overlay must fit the reserved window, but any number of self-contained overlay files can be swapped through the same window, so total logical code can exceed the arena. Each overlay has its own persistent Flash extent and CRC manifest, reloading the active overlay is a no-op, and switching invalidates pointers into the old image by design.*

