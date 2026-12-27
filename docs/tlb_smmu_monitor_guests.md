---
title: "Soft-MMU, OS Monitor & Cross-ISA Guest Execution"
subtitle: "A concise plain-English guide to libtlb_smmu, dual-root SMP monitoring, and running ARM and RISC-V apps side by side on RP2350"
date: "27 December 2026"
---

# 1. The Big Idea: Virtual Memory + Two CPUs in One Chip

The Raspberry Pi **RP2350** has two unusual hardware properties that shape everything in **RP2350-UnixMixt**:

1. **No hardware MMU:** Like most microcontrollers, it cannot translate virtual addresses in silicon. It only has a hardware **protection unit** (ARMv8-M **MPU** on Cortex-M33, **PMP** on Hazard3 RISC-V) that can *block* an address range and raise a CPU fault.
2. **Two switchable ISAs per core:** Each of its two processor sockets holds *both* an **ARM Cortex-M33** and a **Hazard3 RISC-V** CPU. A register called **`ARCHSEL`** (`0x40120158`) picks which CPU wakes up when a core resets—so Core 0 can run ARM while Core 1 runs RISC-V, or vice versa!

RP2350-UnixMixt turns those two features into a miniature Unix-like OS:

- **`libtlb_smmu` (Software MMU + Soft-TLB)** traps every data access to a **256 MB virtual window** (`0x60000000`–`0x6FFFFFFF`), giving every process its own private address space backed by SRAM frames, fast QSPI PSRAM swap, and 1 GB of microSD swap.
- **The OS Monitor** boots as a symmetric 2-core **µOS++ IIIe SMP** kernel (either **ARM root** or **RISC-V root** from the same source tree), enforces optional hardware user-mode sandboxing (`exec -u`), and hot-switches Core 1's ISA whenever you launch an opposite-ISA app.
- **Guest Supervisors (`rv_sup` / `arm_sup`)** run opposite-ISA apps natively on Core 1 and forward their syscalls, virtual memory faults, and heap requests back to Core 0 through a **1 KB shared SRAM mailbox** (`0x2007F000`).

> *Scope note:* For how `.lib` files are discovered on the SD card, streamed to Flash XIP, and shared across processes via fixed virtual addresses (`0x6F000000`–`0x6FEFFFFF`), see the companion guide **`docs/shared_libraries_explained.md`**. This document focuses on the Soft-MMU internals, the OS monitor, and cross-ISA guest execution.

**Code:** `os_config.json`, `cmake/os-config.cmake` (system constants); `tlb_smmu/include/tlb_smmu/tlb_smmu.h` & `posix.h` (Soft-MMU API); `tests/rp2350-unix-lite/main.cpp` (dual-root OS monitor); `tests/rp2350-unix-mixt/shared/guest_bridge.h` (mailbox contract).

---

# 2. Software MMU & Soft-TLB (`libtlb_smmu`)

In plain English, `libtlb_smmu` turns a simple hardware "keep out" fence into full Linux-style demand-paged virtual memory.

![Software MMU and Soft-TLB translation pipeline](figures/smmu_guide/01_smmu_va_translation.svg){width=100%}

## 2.1 The Hardware Trap Fence (No Execution in VRAM)

At boot (and whenever Core 1 rejoins native SMP), each core calls `tlb_mpu_install()` to arm the hardware trap over the 256 MB window `0x60000000`–`0x6FFFFFFF`:

- **ARM Cortex-M33 (`tlb_mpu.c`):** Installs **two identical overlapping MPU regions** (`XN=1, AP=00`, ARMv8-M rule RLLLP). Overlapping regions always trigger a `MemManage` fault—even for privileged kernel or app code—while `PRIVDEFENA` leaves normal Flash, SRAM, and PSRAM running at full native speed.
- **Hazard3 RISC-V (`tlb_pmp_rv.c`):** Installs NAPOT entry 0 over `0x60000000`–`0x6FFFFFFF` with no permissions and sets bit 0 of Hazard3's custom **`PMPCFGM0`** (`0xBD0`), so the rule traps **both** M-mode and U-mode accesses.

Instruction fetches from VRAM are never emulated (ARM accepts only data `MMARVALID|DACCVIOL`; RISC-V only load/store `mcause` 5/7). Code always executes directly from Flash XIP; VRAM is strictly for data.

**Code:** `tlb_smmu/src/tlb_mpu.c` — `tlb_mpu_install()` (ARM PMSAv8 RLLLP); `tlb_smmu/src/tlb_pmp_rv.c` — `tlb_mpu_install()` (Hazard3 PMP0 + `PMPCFGM0`).

## 2.2 Per-Core ASID-Tagged Soft-TLB (32 Entries)

Walking page tables on every fault would be slow. Instead, each CPU core keeps a tiny **Software TLB** in SRAM (`tlb_internal.h`): **16 sets × 2 ways (LRU) = 32 entries per core**.

- Every entry is tagged with **`(ASID << 16) | VPN`**, where `ASID` is the process's unique 16-bit Address Space ID (`tlb_space_t`) and `VPN` is the 16-bit virtual page number (`(va - 0x60000000) >> 12`).
- **Zero context-switch flushes:** Because entries carry the ASID, switching µOS++ threads never flushes the Soft-TLB.
- **Zero-IPI SMP shootdowns:** Both cores share one hardware SIO spinlock (`tlb_port_lock`). When a page is evicted or unmapped, `tlb_shootdown_page_l()` directly clears matching entries in both cores' TLB arrays while holding that lock—no cross-core interrupt needed.
- **Fast hit latency:** About **~2.12 µs** end-to-end on the native core, including trap entry, lookup, and instruction emulation.

**Code:** `tlb_smmu/src/tlb_internal.h` (`tlb_entry_t`, `tlb_set_t`, `tlb_make_tag()`, `tlb_set_index()`); `tlb_smmu/src/tlb_core.c` — `tlb_lookup_l()`, `tlb_insert_l()`, `tlb_shootdown_page_l()`, `tlb_flush_asid_l()`; `tlb_smmu/src/ports/rp2350_uos_smp.cpp` & `rp2350_uos_smp_rv.cpp` (`tlb_port_lock()`).

## 2.3 Lazy 2-Level Page Tables & VMAs (in PSRAM)

If the Soft-TLB misses, `tlb_touch_l()` walks the process's **2-level page table** stored in a 512 KB PSRAM table pool (`0x11000000`):

- **Virtual Address split:** `0x6` (4-bit window) | **8-bit L1 index** (256 × 1 MB chunks) | **8-bit L2 index** (256 × 4 KB pages) | **12-bit byte offset**.
- **Allocated on demand:** A brand-new `tlb_space_t` costs only **16 bytes of SRAM**. Its 2 KB VMA table (up to 85 VMAs), 2 KB L1 directory, and 2 KB L2 tables (256 × 8-byte PTEs) are taken from PSRAM *only* when a process actually maps or touches a page—so apps that never use VRAM pay zero page-table overhead.
- **Private first, global SHM fallback:** `tlb_touch_l()` checks the process's private `tlb_space_t` first; if no private VMA covers the address, it falls back to **`G.global` (ASID 0)**, which backs the top **1 MB Named Shared Memory window** (`0x6FF00000`–`0x6FFFFFFF`, 16 segments). Because both native apps and Core 1 guests access `G.global`, an ARM app and a RISC-V app can share lock-free rings in `0x6FF00000` directly!

**Code:** `tlb_smmu/src/tlb_core.c` — `tlb_touch_l()`, `tlb_pte_get_l()`, `tlb_table_alloc_l()`, `tlb_space_init()`, `tlb_space_destroy()`; `tlb_smmu/src/tlb_vma.c` — `tlb_vma_find_l()`, `tlb_mmap_in()`, `find_free_va_l()`; `tlb_smmu/src/tlb_shm.c` — `tlb_shm_open()`, `tlb_shm_close()`, `tlb_shm_unlink()`.

## 2.4 Instruction Decoding & Emulation

Once `tlb_touch_l()` returns the physical SRAM address inside the resident 4 KB frame, the trap handler emulates the faulting machine instruction and advances the saved PC:

- **ARM (`tlb_fault_m33.S` + `tlb_emulate.c`):** Saves `r4–r11` (and lazily saves `s0–s31` *only* when the faulting halfword is a VFP load/store `0xECxx`/`0xEDxx`), decodes Thumb-16/Thumb-32 loads, stores, load/store-multiples (`LDM`/`STM`), FPU ops, and software-tracked `LDREX`/`STREX` exclusives (`tlb_excl_t`).
- **RISC-V (`tlb_emulate_rv.c`):** Decodes RV32I, compressed RV32C, and atomic RV32A (`LR.W`, `SC.W`, `AMO*`) instructions, maintaining per-core reservation state for cross-core atomics.

**Code:** `tlb_smmu/src/tlb_fault_m33.S` (`tlb_memmanage_entry`, `tlb_hardfault_entry`); `tlb_smmu/src/tlb_emulate.c` (`tlb_fault_dispatch()`, `tlb_emulate_l()`); `tlb_smmu/src/tlb_emulate_rv.c` (`riscv_trap_exception_hook()`).

---

# 3. Elastic SRAM Arena & Two-Tier Swap

With only 520 KB of SRAM on the RP2350, carving SRAM into rigid static buckets wastes memory. Instead, the OS merges the Soft-MMU's physical page frames and the process memory pool into **one unified SRAM arena (`s_sram`)** backed by a **two-tier swap engine**.

![Elastic SRAM arena and two-tier PSRAM plus microSD swap hierarchy](figures/smmu_guide/02_arena_and_swap.svg){width=100%}

## 3.1 One Elastic SRAM Arena (`s_sram`)

`s_sram` is **388 KB (97 × 4 KB frames)** on the ARM root and **344 KB (86 × 4 KB frames)** on the RISC-V root:

- **When the system is idle:** `libtlb_smmu` can use *every* free 4 KB frame in the arena as a large virtual-memory page cache.
- **When apps start:** The process pool borrows 4 KB runs from the arena via **`tlb_frames_lend()`** for process descriptors (~0.9 KB), stacks, and heaps. If a needed frame holds a VRAM page, it is evicted cleanly first.
- **Hard safety floor (`frames_min_kb = 64`):** The Soft-MMU always keeps at least **16 frames (64 KB)** that the process pool may never borrow, ensuring page faults always have room to make progress.
- **When apps exit:** Freed pool blocks return immediately to `libtlb_smmu`. With `TLB_POISON_FREE` enabled, freed frames are tagged and filled with a poison pattern checked on next allocation to catch any stray write immediately.

**Code:** `tlb_smmu/src/tlb_core.c` — `tlb_frames_lend()`, `tlb_frame_meta_t`; `tests/rp2350-unix-lite/main.cpp` (`s_sram`, `blk_alloc()`, `blk_free()`, `proc_take_sram()`, `proc_free_sram()`).

## 3.2 Clock Eviction & Two-Tier Swap (`backend_tiered.c`)

When `frame_alloc_l()` needs a frame and none are free, a **second-chance clock sweep** scans unpinned, unlent frames:

1. If `TLB_PTE_ACCESSED` is set, clear it and move on (giving hot pages a second chance).
2. Otherwise, shoot down the page from both cores' Soft-TLBs.
3. **Clean page (`!TLB_PTE_DIRTY`):** Simply drop it (**zero swap I/O**; direct Flash/zero-fill pages can always be reconstructed).
4. **Dirty page:** Write the 4 KB frame to swap via **`backend_tiered.c`**, which stitches two storage tiers into one flat swap address space (tracked by a 32 KB bitmap at the top of PSRAM):
   - **Tier 1 — Fast QSPI PSRAM** (5.5 MiB / 1,400 slots on ARM; 6.5 MiB / 1,656 slots on RISC-V): Driven at 125 MHz with 32-bit RP2350 DMA (~71 µs write, ~89 µs read). Always allocated first—so working sets under ~5.5 MB cause **zero SD card wear**.
   - **Tier 2 — Cold 1 GB microSD Swap** (MBR Partition 2, up to 262,144 total 4 KB slots): SPI1 @ 41.66 MHz (or opt-in PIO0 4-bit SDIO). Dirty pages spill here only when PSRAM Tier 1 is full, lighting the board's GP5 LED during SD I/O.
5. **SMP lock hygiene:** `tlb_prepare_l()` performs slow swap reads/writes with the spinlock *released*, so the other core never stalls waiting on microSD I/O.

**Code:** `tlb_smmu/src/tlb_core.c` — `frame_alloc_l()`, `tlb_prepare_l()`; `tlb_smmu/src/backends/backend_tiered.c` — `tlb_backend_tiered_init()`, `tiered_read_page()`, `tiered_write_page()`; `tlb_smmu/src/backends/backend_memory.c`, `backend_sdcard.cpp` (`tlb_sd_init()`), `backend_sdio_pio.cpp`.

---

# 4. The OS Monitor: Dual-Root SMP, User Mode & ISA Switching

RP2350-UnixMixt builds **both** the ARM root (`rp2350-unix-lite.elf`) and the RISC-V root (`rp2350-unix-mixt-rv.elf`) from the **same** `main.cpp` using a single compile-time switch (`ROOT_RV`).

![OS Monitor dual-root SMP, dynamic Core 1 ISA switching, and hardware user mode](figures/smmu_guide/03_os_monitor_dual_root.svg){width=100%}

## 4.1 Normal Operation: Unpinned Dual-Core SMP

Under normal load (no opposite-ISA guest running), both cores run the same root ISA (`ARCHSEL = 0x0` ARM+ARM, or `0x3` RV32+RV32) under **µOS++ IIIe SMP**:

- Both cores pull native threads from **one shared ready queue** (`AFF=0+1`; no thread is ever pinned).
- Cross-core wake-ups (IPIs) use the **SIO FIFO interrupt** on ARM and the **CLINT `msip` software interrupt** on RISC-V.
- **Process admission is dynamic** up to `MAX_PROC_SLOTS = 16` (`s_procs[16]` holds pointers to pool-allocated descriptors), and `memstat` measures each app's actual stack high-water mark and heap peak at exit to right-size future runs automatically.
- **Flash-write parking:** Because QSPI Flash and PSRAM share one QMI controller, erasing/programming a 4 KB Flash sector parks Core 1 briefly in an SRAM loop (`cpu_online(1, false)` for native SMP, or `sup_halt_req` for a guest supervisor).

**Code:** `tests/rp2350-unix-lite/main.cpp` (`ROOT_RV`, `proc_spawn()`, `proc_launch()`, `flash_txn_begin()`); `tlb_smmu/src/ports/rp2350_uos_smp.cpp` & `rp2350_uos_smp_rv.cpp` (`tlb_uos_smp_init()`, `tlb_uos_bind_thread()`, `tlb_uos_core1_park_request()`); `tlb_smmu/src/ports/flash_rp2350.cpp` (`mu_flash_run()`).

## 4.2 Hardware User-Mode Monitor (`exec -u`)

By default, native apps run privileged so they have zero syscall overhead. Launching a native app with **`exec -u`** (or setting `UNIX_NEEDS_USER` in `UNIX_APP_NEEDS`) activates hardware isolation (`user_mode.hpp`):

- **Unprivileged CPU mode:** ARM sets `CONTROL.nPRIV = 1` + hardware stack limit `PSPLIM`; RISC-V switches the thread to **U-mode** and locks down PMP entries `2..6` (plus entry 7 hiding RP2350's hardwired peripheral/ROM entries 8..10).
- **Strict memory whitelist:** Hardware MPU/PMP permits **only** read+execute on app Flash and read+write (non-executable) on that process's own stack, heap, globals, and library window. Touching OS SRAM, peripherals, or another app faults immediately and terminates *only* the offending app.
- **Dual-stack syscall gate:** Each user thread has a separate kernel stack (`kstack`) and user stack (`usp`). System calls cross through a single verified `svc` (ARM) or `ecall` (RISC-V) instruction in `user_gate`, which checks the caller address, raises privilege, swaps to `kstack`, executes the syscall, and drops privilege on return.

**Code:** `tests/rp2350-unix-lite/user_mode.hpp` — `user_t`, `user_prepare()`, `user_mpu_load()`, `user_switch_in()`, `user_gate`, `tlb_port_user_access()`.

## 4.3 Hot-Switching Core 1's ISA (`core1_enter_guest` / `core1_leave_guest`)

When you run an opposite-ISA app (e.g., `exec hello-riscv.elf` on the ARM root), the OS monitor transforms Core 1 without stopping Core 0 or killing any native app:

1. **Drain Core 1 gracefully:** `core1_enter_guest()` calls `os::rtos::scheduler::cpu_online(1, false)`. Core 1 stops picking up ready threads and drops into its idle loop while Core 0 seamlessly runs all native threads (no thread affinity changes!).
2. **Load supervisor & flip `ARCHSEL`:** Core 0 copies the opposite-ISA supervisor (`rv_sup.bin` → `0x2007C000`, or `arm_sup.bin` → `0x2007A000`), clears the 1 KB mailbox at `0x2007F000`, and writes `ARCHSEL` (`0x2` for ARM+RV32, or `0x1` for RV32+ARM).
3. **Hardware reset & boot ROM launch:** Core 0 pulses `PSM_FRCE_OFF.PROC1` (bit 24 of `0x40018004`) to reset Core 1 into the new CPU architecture, then sends the RP2350 boot ROM's 6-word SIO FIFO launch sequence (`{0, 0, 1, vtor, sp, entry}`).
4. **Handshake:** Within ~1 ms, the guest supervisor boots, installs its own local MPU/PMP trap fence over `0x60000000`–`0x6FFFFFFF`, and writes its magic word (`"RV32"` or `"ARM3"`) into `GUEST_BRIDGE->sup_alive`.
5. **Switching back (`core1_leave_guest`):** When the last guest app exits or is killed, Core 0 halts the supervisor (`sup_halt_req = 1`), restores `ARCHSEL` to the native ISA, resets Core 1 back into the native kernel entry, reinstalls its native MPU/PMP trap window, and calls `cpu_online(1, true)`. Core 1 rejoins SMP immediately.

**Code:** `tests/rp2350-unix-lite/main.cpp` — `core1_enter_guest()`, `core1_leave_guest()`.

---

# 5. Cross-ISA Guest Execution & the 1 KB RPC Mailbox

Once Core 1 is running the opposite ISA, **Core 1's guest supervisor** and **Core 0's `guest-proxy` thread** cooperate through a single **1 KB shared SRAM mailbox** (`rv_bridge_t` at `0x2007F000`, `guest_bridge.h`). Because both Cortex-M33 and Hazard3 RV32 are 32-bit little-endian (`ILP32`), the C struct layout is byte-for-byte identical on both CPUs!

![Cross-ISA guest execution through the 1 KB shared SRAM mailbox](figures/smmu_guide/04_guest_mailbox_rpc.svg){width=100%}

## 5.1 What Runs on Core 1 (`rv_sup` & `arm_sup`)

Both supervisors live permanently in reserved top-of-SRAM slots (so they keep working even while Flash/PSRAM are offline during Flash writes):

| Guest Supervisor | Root OS | SRAM Slot | Flash XIP Companion | Capabilities |
|---|---|---|---|---|
| **`rv_sup`** (`rv_sup.c`) | ARM root | 8 KB @ `0x2007C000` (uses 6.3 KB) | `rv_sup_xip` (34 KB @ `0x103F0000`) | RV32I/C/A trap emulator, cooperative scheduler, C/C++ runtime + DWARF unwinder |
| **`arm_sup`** (`arm_sup.c`) | RISC-V root | 20 KB @ `0x2007A000` (uses 19.3 KB) | *(all in SRAM)* | Thumb-16/32 + VFP + LDREX/STREX trap emulator, cooperative scheduler, C++ runtime + `.ARM.exidx` unwinder |

- **Up to 6 simultaneous guest tasks (`guest_max_tasks`):** Core 0 allocates a mailbox task slot (`tasks[0..5]`, 84 bytes each, decoupled from the 16 process slots), fills in the guest app's Flash XIP `code_addr`, SRAM `stack_lo`/`stack_top`, `heap_lo`/`heap_hi`, `.init_array`/`.fini_array`, and `lib_hdr`, then sets `cmd = 1`. Core 1 runs all live guest tasks in a lightweight cooperative round-robin scheduler.
- **Fault containment:** If a guest executes an illegal instruction or bad memory access outside VRAM, the supervisor records `bad_mcause`/`bad_mepc`/`bad_va`, cleans up its C++ unwind tables, marks **only that task** `RV_TASK_DONE` with `exit_code = -99`, and continues running all other guest tasks cleanly.

**Code:** `tests/rp2350-unix-lite/rv_sup/rv_sup.c` (`rv_sup_main()`, `rv_trap_handler()`, `rv_abort_task()`, `rv_mem_op()`), `rv_entry.S`, `rv_rt.c`; `tests/rp2350-unix-mixt/arm_sup/arm_sup.c` (`arm_sup_main()`, `arm_fault_handler()`, `arm_mpu_install()`), `arm_entry.S`, `arm_rt.c`.

## 5.2 How Guest Syscalls, VRAM Faults & Growing Heaps Flow to Core 0

Guest code executes directly from Flash XIP at full Core 1 speed. Whenever it needs an OS service or touches VRAM (`0x60000000`–`0x6FFFFFFF`), the supervisor issues a synchronous **RPC** over the mailbox (`rv_rpc()` / `arm_rpc()`):

1. Core 1 writes `rpc_slot`, `rpc_op`, and arguments `rpc_a0..a3`, executes a memory barrier (`fence w,w` / `dmb`), and increments **`rpc_req_seq`**.
2. Core 1 spins waiting for `rpc_ack_seq == rpc_req_seq`—*while also watching `sup_halt_req`* so if Core 0 needs to write Flash during the RPC, Core 1 pauses safely in SRAM and resumes automatically once `sup_halt_req` clears.
3. On Core 0, **`guest-proxy`** (an unpinned µOS++ thread serving up to 16 RPCs per burst before yielding) sees `rpc_req_seq != rpc_ack_seq`, maps `rpc_slot` back to the guest's `proc_slot_t`, binds its `p->space` (ASID), and dispatches:
   - **VRAM & SHM (`RV_RPC_VMEM_READ/WRITE/AMO/LR/SC`, `MMAP`, `MUNMAP`, `SHM_OPEN`):** Calls directly into Core 0's `libtlb_smmu` (`tlb_space_access`, `tlb_mmap_in`) using the guest's own ASID—giving opposite-ISA apps the exact same 256 MB VRAM, 2-tier swap, and cross-ISA `0x6FF00000` shared memory as native apps!
   - **Growing guest heaps (`RV_RPC_HEAP_GROW = 29`):** When `malloc()` inside `rv_rt.c`/`arm_rt.c` exhausts a guest's initial 8 KB heap, Core 1 requests a new region; Core 0 allocates up to 4 extra blocks from the SRAM pool (or the 1 MB PSRAM heap on ARM root) and frees them automatically when the guest exits.
   - **Unix syscalls (`RV_RPC_CALL = 30`):** Forwards terminal I/O (PTYs), pipes, FAT32 file operations, and process control into the exact same 30-entry `unix_abi.h` handlers used by native apps (returning `-U_EAGAIN` instead of blocking Core 1's scheduler so other guest tasks keep running!).
4. Core 0 writes `rpc_ret` and `rpc_out`, issues a barrier, and bumps **`rpc_ack_seq`**. Core 1 reads the result and resumes the guest instruction!

**Code:** `tests/rp2350-unix-mixt/shared/guest_bridge.h` & `tests/rp2350-unix-lite/rv_sup/rv_bridge.h` (`rv_bridge_t`, `rv_task_slot_t`, `RV_RPC_*`); `tests/rp2350-unix-lite/rv_sup/rv_sup.c` (`rv_rpc()`, `rv_heap_grow()`); `tests/rp2350-unix-mixt/arm_sup/arm_sup.c` (`arm_rpc()`, `arm_heap_grow()`); `tests/rp2350-unix-lite/main.cpp` (`guest_proxy_func()`).

## 5.3 Quick Reference: Native vs. Guest Execution

| Aspect | Native App (Root ISA) | Guest App (Opposite ISA) |
|---|---|---|
| **Runs on** | Core 0 or Core 1 (SMP, unpinned) | Core 1 only (`rv_sup` or `arm_sup`) |
| **Code execution** | Direct Flash XIP (`0x104xxxxx`) | Direct Flash XIP (`0x104xxxxx`) |
| **Stack & heap** | SRAM pool (+ up to 7 grown heap regions) | SRAM pool (+ up to 4 grown regions via `RV_RPC_HEAP_GROW`) |
| **VRAM access (`0x60000000+`)** | Local MPU/PMP trap → Soft-TLB (~2.1 µs) | Core 1 trap → Mailbox RPC → Core 0 `libtlb_smmu` |
| **Shared Memory (`0x6FF00000`)** | Full POSIX named SHM (ASID 0) | **Same ASID 0 SHM** — interoperates directly with native apps! |
| **Hardware isolation (`exec -u`)** | Supported (ARM MPU / RV32 PMP + `svc`/`ecall`) | Fault containment per task (`exit -99`); U-mode not yet enabled |
| **Fault / `kill -9` recovery** | Thread aborted; `tlb_space_destroy()` frees all resources | Task marked `DONE (-99)`; Core 0 reaps space; last exit restores SMP |

---

# 6. Compiling & Running OS Apps Natively on Linux

Every portable app written for RP2350-UnixMixt can also be compiled with your host's `gcc`/`g++` and executed directly on a **native Linux PC**—without an RP2350 board or emulator. This fast feedback loop validates algorithms, threading, inter-process shared memory, and C++ runtime behavior in seconds.

*(For how `.lib` shared libraries compile into standard Linux `.so` objects—including `-fPIC -shared`, `-rdynamic` callbacks, and cyclic libraries—see Section 10 of **`docs/shared_libraries_explained.md`**.)*

![Mapping RP2350 libunix syscalls onto native Linux POSIX APIs via host/unix_host.h](figures/smmu_guide/05_linux_host_shim.svg){width=100%}

## 6.1 The Thin Compatibility Shim (`host/unix_host.h`)

On the RP2350, apps include `unix.h` to talk to the OS monitor and `libtlb_smmu`. When compiled on Linux (`#ifdef __linux__`), the exact same source includes **`tests/rp2350-unix-mixt/host/unix_host.h`**, a single header-only shim that maps the RP2350 syscall surface onto ordinary Linux POSIX facilities:

| RP2350-UnixMixt API | Hardware / OS Monitor on RP2350 | Native Linux Mapping (`unix_host.h`) |
|---|---|---|
| `mmap()` / `munmap()` | `libtlb_smmu` 256 MB trap window (`0x60000000+`) | `host_mmap()`: drops `MAP_FIXED` (treats address as a hint), adds `MAP_PRIVATE` when anonymous |
| `sys_vmalloc()` / `sys_vread()` / `sys_vwrite()` | Guarded VRAM allocation + bulk Soft-MMU copy | Standard `malloc()` / `free()` and `memcpy()` |
| `sys_shm_open()` / `close()` / `unlink()` | Global ASID 0 SHM (`0x6FF00000`, cross-ISA) | POSIX `shm_open("/unixmixt_...")` + `ftruncate()` + `mmap(MAP_SHARED)` in `/dev/shm` |
| `sys_thread_create()` / `sys_thread_join()` | µOS++ IIIe SMP worker thread on Core 0/1 | `pthread_create()` / `pthread_join()` (up to `HOST_MAX_THREADS = 8`) |
| `sys_atomic_add()` | ARM `LDREX`/`STREX` or RV32 `AMO` | Compiler builtin `__atomic_fetch_add(..., __ATOMIC_SEQ_CST)` |
| `sys_should_stop()` / `sys_getc_nonblock()` | Shell `kill`/Ctrl-C flag & PTY ring buffer | `SIGINT`/`SIGTERM` handler (`g_host_stop`) + `select()` / non-canonical `termios` on `stdin` |
| `sys_write_file()` / `sys_read_file()` | FAT32 partition 1 on microSD | Translates 8.3 names (`"HELLO   LOG"` → `HELLO.LOG`) in the current directory |
| `sys_flash_map()` / `sys_flash_mmap[_rw]()` | Flash App Store XIP pointer or CoW VRAM view | Reads ordinary file from current directory into `malloc` or `mmap` (`mprotect(PROT_READ)` for RO) |
| `UNIX_APP_NEEDS(...)` / `sys_getasid()` | `.unix_needs` ELF section / 16-bit SMMU ASID | Empty macro / returns constant `1` |

Because `sys_shm_open()` uses real Linux `/dev/shm` mappings, **multi-process tests run as genuine separate Linux processes**—for example, `shm_cpp_prod_arm` and `shm_cpp_cons_riscv` (or `tsnd` and `trcv`) exchange live messages through shared memory on Linux just as ARM and RISC-V cores do on the RP2350!

## 6.2 Building, Running & Knowing the Boundary

Build and run all 44 host-Linux tests (built-in apps, 1000×1000 threaded solvers, two-process SHM loops, shared-library fixtures, and `huge`) with one command:

```sh
make -C tests/rp2350-unix-mixt/host          # Compiles binaries -> build/host/bin/, libs -> build/host/lib/
make -C tests/rp2350-unix-mixt/host test     # Executes run_host_tests.py (44 passed / 0 failed)
```

> **Portability gate vs. board test:** `unix_host.h` is intentionally a thin POSIX wrapper, **not** an RP2350 emulator. It verifies app/library compilation, algorithms, concurrency, SHM protocols, and C++ exceptions in seconds—while Soft-MMU page faults, 2-tier PSRAM/microSD swap, Flash XIP streaming, hardware `exec -u` MPU/PMP isolation, and Core 1 `ARCHSEL` ISA switching remain verified on the real board via `./shell.sh --root arm|riscv --test`.

**Code:** `tests/rp2350-unix-mixt/host/unix_host.h` (`host_mmap()`, `sys_vmalloc()`, `sys_vread()`, `sys_vwrite()`, `sys_shm_open()`, `sys_thread_create()`, `sys_atomic_add()`, `sys_should_stop()`, `sys_write_file()`, `sys_flash_map()`, `sys_flash_mmap()`, `sys_flash_mmap_rw()`); `tests/rp2350-unix-mixt/host/Makefile`, `run_host_tests.py`.

