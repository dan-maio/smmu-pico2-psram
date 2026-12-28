---
title: "RP2350-UnixMixt on a PSRAM RP2350-PiZero"
subtitle: "A short tour of cortex-m33-pico2: a software MMU, dynamic process slots, dual-ISA guests, and three ways to share libraries"
date: "December 2026"
---

`/home/dan/Downloads/cortex-m33/cortex-m33-pico2/` is a compact C++ operating system for the **Waveshare RP2350-PiZero** — a 250 MHz microcontroller with 520 KB SRAM, 16 MB QSPI Flash, 8 MB PSRAM, a microSD slot, and **no hardware MMU**. It gives that chip a Linux-like feel: a shell, processes, FAT32, threads, shared memory, `mmap`, C/C++ apps, and shared libraries.

The central trick is to **build the MMU in software** from the chip’s MPU/PMP permission faults. One codebase boots as an **ARM root** (two Cortex-M33 cores) or a **RISC-V root** (two Hazard3 cores); an app for the *other* instruction set runs as a **guest on Core 1**. Code always executes in place from Flash (XIP); big and writable data lives in a virtual-memory window backed by SRAM, PSRAM, and SD.

![Overview of cortex-m33-pico2: Core 0 root OS and Core 1 native or guest, a 256 MB virtual-memory window split into a 240 MB private window, 15 MB fixed shared-library data and 1 MB global SHM, backed by Flash, PSRAM, SRAM and microSD; three library paths.](diagrams/summary-architecture.svg){width=100%}

## Seven ideas that make it work

### 1. VMEM: a software MMU made from a trap

`libtlb_smmu` marks the whole **256 MB VRAM window** (`0x60000000`–`0x6FFFFFFF`) as no-access and non-executable via the ARM MPU or RISC-V PMP. Any data access faults; the handler decodes the instruction, finds the process’s page, and **emulates the load or store in software**. Each process therefore sees 255 MB of private virtual memory plus 1 MB of global POSIX-style shared memory; a 15 MB sub-range is reserved for globally shared-library data. Apps use `mmap`, `sys_vmalloc`, `.vram_bss`, and large `new[]` normally. **Code never runs from VRAM** — instructions and `.rodata` stay in Flash XIP. **No-PSRAM:** the same scheme with a **32 MB** window and page tables in SRAM (details in the comparison section below).

### 2. Soft-TLB, demand page tables, and three physical tiers

Each core has a 32-entry, 2-way, ASID-tagged **Soft-TLB** in SRAM — a small lookup cache for page translations. A 16-bit ASID identifies the process, so switching apps does not flush it; updates clear stale entries in both cores without IPIs. A hit costs about **2.1 µs**, a miss walks two-level demand page tables whose 2 KB L2 tables live in a 512 KB PSRAM pool. Pages are 4 KB and come from three tiers: **SRAM frames** (fastest, shared arena with the process pool), **PSRAM swap** (~55/45 MB/s), and **microSD cold swap** (1 GB, last resort). A clock-LRU policy moves cold pages down and reloads them on demand.

### 3. Slots are dynamic resource bundles, not fixed rooms

A process slot is a logical admission unit (up to 16), not a fixed memory partition. When the OS admits a process it allocates what that process needs: a `tlb_space_t` with its own ASID and page tables; descriptor, stacks, and heap from the shared SRAM pool; a PSRAM **Cache Data** block for the app’s globals; optionally a **64 KB PSRAM library window** for its libraries’ data (eight windows pooled, allocated only when needed); and, for a guest, a Core 1 mailbox task independent of the slot index. `max_procs` is only an optional cap (default `0` = OS decides). The self-test runs 12 concurrent apps on both roots.

### 4. An OS-like userland that is also testable on a PC

On top of µOS++ IIIe SMP, the project provides a small POSIX-style world: an interactive UART shell (`exec`, `spawn`, `wait`, `kill`, `ps`, `free`, `lib`, FAT32 commands), ~30 system calls in `libunix`, threads, shared memory, `mmap`, and C/C++ runtime support (exceptions, RTTI). `mux.py` gives each app its own terminal window over one UART, up to eight at once. A hardware **user mode** (`exec -u`) runs native apps and guests without privilege, with their threads, growing heap, libraries and C++ exceptions; every pointer they pass to the OS is checked. The same app and library sources build on Linux against a POSIX shim, so most logic is tested on a PC before flashing. It is not Linux: no `fork`, most apps are privileged by default, and the system is deliberately small and board-specific.

### 5. Guest apps: the other instruction set on Core 1

Each image carries a supervisor for the opposite ISA (`rv_sup` on the ARM root, `arm_sup` on the RISC-V root). Native apps are µOS++ threads. To run an app built for the other ISA, Core 0 places it in Flash, fills a 1 KB mailbox task, switches Core 1 via `ARCHSEL`, and starts the guest supervisor. The guest keeps its own address space and page tables on Core 0; its system calls and trapped VRAM accesses travel over the mailbox to a `guest-proxy` thread on Core 0, which acts on the guest’s `tlb_space_t`. The supervisor ships the guest C/C++ runtime, so ARM and RISC-V apps run side by side, with globals, `new`/`delete`, exceptions, and RTTI. Guest VMEM accesses are slower because each trap adds a cross-core round trip.

### 6. Code in Flash, linked at `exec`, cached in a Flash app store

Apps are ordinary C/C++ programs compiled as `ET_REL` non-PIC `.elf` files; libraries are `.lib` files. Both sit on the FAT32 SD card. There is no manifest: `exec` scans undefined symbols, finds the needed libraries (up to 15, cycles grouped as one unit), and links the closure. Linking is **streamed directly into a 12 MB Flash app store** with a patched SCL `scl::reloc` loader: code and exports pass through a 4 KB sector buffer straight to Flash, so no whole-file RAM copy is needed. The linked code runs XIP and stays cached; unused entries are evicted oldest-first. A second concurrent instance of the same app gets its own Flash copy.

### 7. Three ways to share a library

::: {.table-small}
| Flavor | Shared code | Writable data | Cost and best use |
|---|---|---|---|
| **Per-app** (`FK_APP`) | Linked into the app’s Flash extent | App’s PSRAM Cache Data block | Needed when a library imports app callbacks; one copy per app, direct and fast |
| **Per-slot** (`FK_LIBUNIT`) | One Flash XIP copy per process slot, reused by apps in that slot | That slot’s 64 KB PSRAM window | Direct PSRAM access, **no traps**; default for ordinary libraries, `libc`, hot stateful code |
| **Global fixed-VA** (`FK_LIBSHARE`, `.unix_share`) | **One Flash XIP copy per ISA for all slots** | Fixed VA `0x6F001000+` in a 15 MB window; private CoW page per process seeded from a Flash template | No PIC/GOT/PLT; private data per process, but every library-data access traps (~2.1 µs hit), so cold, state-light libraries only (`shc`, `cppsh`) |
:::

The third path is the boldest trick. A library carrying a `.unix_share` section is linked once with code in Flash and data at a fixed virtual address. At launch each process maps that same VA copy-on-write from the shared Flash template through the Soft-MMU: the first read copies the template into a private SRAM frame, the first write breaks CoW. App A and App B run identical code bytes and both see `s_base` at `0x6F001000`, yet each has its own value; the `0x6F000000` page holds each process’s private `__unix_sys` API pointer. A self-test maps one unit into two address spaces, writes different values at the same VA, and confirms the Flash template is unchanged.

## One `exec`, end to end

1. **Plan.** The shell opens the app from FAT32, reads its stack/heap requests, scans `.lib` files, builds the import graph, and classifies units as per-app, per-slot, or global fixed-VA.
2. **Link or reuse.** A matching Flash entry is reused; otherwise units and the app are measured and stream-linked into the Flash app store in a power-cut-safe transaction.
3. **Launch.** The OS admits a process, creates its ASID/page tables, allocates SRAM and PSRAM blocks, maps fixed-VA library data, and starts either a native thread or a guest task.
4. **Run and exit.** Constructors run in dependency order, then `main(argc, argv)`. On exit, destructors run, the address space frees its frames, swap, tables, and VMAs, and the pool blocks return for reuse; the Flash code remains cached.

## PSRAM vs no-PSRAM: what changes in `PICO2/mmu-pico2`

`/home/dan/Downloads/PICO2/mmu-pico2/` is the same RP2350-UnixMixt design with the **PSRAM-dependent parts compiled out**. It targets a standard Raspberry Pi Pico 2 (RP2350A, 4 MB Flash) or a WeAct RP2350B board (16 MB Flash); both have 520 KB SRAM and no PSRAM. The core tricks stay, but the address space shrinks, the memory tiers change, and one library path disappears.

### Virtual memory: 256 MB vs 32 MB

Both trees use the same software-MMU trap window. Only its size and layout change:

::: {.table-small}
| VMEM region | PSRAM tree (`cortex-m33-pico2`) | No-PSRAM tree (`PICO2/mmu-pico2`) |
|---|---|---|
| **Total virtual window** | **256 MB** at `0x60000000`–`0x6FFFFFFF` | **32 MB** at `0x60000000`–`0x61FFFFFF` |
| **General per-process VMEM** (mmap, big data, large heaps) | 240 MB: `0x60000000`–`0x6EFFFFFF` | 27 MB: `0x60000000`–`0x61AFFFFF` |
| **Fixed shared-library data window** | 15 MB: `0x6F000000`–`0x6FEFFFFF`; `__unix_sys` at `0x6F000000`, library data at `0x6F001000+` | 4 MB: `0x61B00000`–`0x61EFFFFF`; `__unix_sys` at `0x61B00000`, library data at `0x61B01000+` |
| **Global named SHM** | 1 MB: `0x6FF00000`–`0x6FFFFFFF` | 1 MB: `0x61F00000`–`0x61FFFFFF` |
| **What one process owns** | 255 MB private (240 + 15) + 1 MB global SHM | 31 MB private (27 + 4) + 1 MB global SHM |
:::

**VMEM is virtual, not RAM.** Only pages that are actually touched consume physical storage. Pages are 4 KB, and the three tiers differ between the boards:

- **PSRAM tree:** 4 KB pages live first in **SRAM frames** from a 64–388 KB ARM / 64–344 KB RISC-V arena shared with the process pool. The 2 KB L2 page tables come from a **512 KB PSRAM pool**. Cold pages go to **PSRAM fast swap** (5.5 / 6.5 MB, plus a 1 MB PSRAM heap on the ARM root), and finally to **microSD cold swap** (1 GB).
- **No-PSRAM tree:** the TLB keeps a **64 KB floor** in SRAM and shares the rest with the 160 KB ARM / 128 KB RISC-V process pool, growing to at most about **56 ARM / 48 RISC-V 4 KB frames** when the pool is empty. Page tables are **48 × 2 KB = 96 KB in SRAM**, not PSRAM. There is **no PSRAM fast-swap tier or PSRAM heap**: cold pages go directly to SD swap.

In both trees, code and `.rodata` never enter this window — they run and are read directly from Flash (XIP).

### Process limits: 3 or 5 vs up to 16

::: {.table-small}
| Limit | PSRAM tree (`cortex-m33-pico2`) | No-PSRAM Pico 2 | No-PSRAM WeAct RP2350B |
|---|---|---|---|
| **Maximum live processes** | Up to **16** admitted dynamically (`max_procs = 0` = resources decide; 12 concurrent apps tested) | **3** (`max_procs = 3`) | **5** (`max_procs = 5`) |
| **Guest tasks on Core 1** (`guest_max_tasks`) | 6 | 3 | 5 |
| **Default stack / heap / second-thread stack** | 16 / 8 / 4 KB | 8 / 4 / 2 KB | 12 / 6 / 3 KB |
| **Extra µOS++ API threads per process** | 2 | 1 | 2 |
| **SRAM process pool** | 260 KB ARM / 216 KB RISC-V | 160 KB ARM / 128 KB RISC-V | 160 KB ARM / 128 KB RISC-V |
| **Flash app store** | 12 MB | 1 MB | 12 MB |
:::

All builds have **16 logical process descriptors**, but the no-PSRAM profiles cap live admission at **3 processes on Pico 2** and **5 on WeAct** because they lack PSRAM and use leaner stacks/heaps. A guest app counts against both limits: Pico 2 can run at most **3 live apps in total**, any mix of native and guest; WeAct at most **5**. The PSRAM tree can admit up to **16** and was tested with **12 concurrent apps** (6 native + 6 guests) on both roots.

### Shared libraries and app storage

Both trees keep the **software MMU, Soft-TLB, dual-ISA guests, streamed Flash linking, and `.unix_share` fixed-VA copy-on-write** path. The difference is how many library paths exist:

- **PSRAM tree:** three paths — per-app `FK_APP`, **per-slot `FK_LIBUNIT`** with a 64 KB PSRAM library window (eight windows pooled), and global `FK_LIBSHARE` in a 15 MB fixed window. Ordinary libraries, `libc`, and hot stateful code use the fast per-slot PSRAM path with no traps.
- **No-PSRAM tree:** two paths — app-linked `FK_APP` (code with the app; globals in the **24 KB SRAM cache-globals region** instead of PSRAM Cache Data), or global `FK_LIBSHARE` in the **4 MB** fixed window `0x61B00000`–`0x61EFFFFF`. There is **no per-slot `FK_LIBUNIT` path and no 64 KB PSRAM window**, so every ordinary unmarked library is **linked into each app that uses it**. Only self-contained `.unix_share` libraries get one global fixed-VA code copy, which is why the cold/state-light restriction on that path matters even more without PSRAM.

## Bottom line

The project is smart because one mechanism is reused for three jobs: the MPU/PMP trap window provides **virtual memory**, forwards **cross-ISA guest memory accesses**, and implements **copy-on-write private data for globally shared libraries**. Around it, a Flash code cache, dynamic resource slots, and a three-tier SRAM/PSRAM/SD memory system turn a 520 KB, MMU-less microcontroller into a convincing small POSIX-like machine — while staying honest about the cost: software-emulated VMEM is much slower than direct SRAM/PSRAM, so traps are paid only where virtual memory earns its keep.

## Glossary

Values are for the PSRAM tree unless marked **no-PSRAM** (`PICO2/mmu-pico2`).

### Hardware, memory, and virtual memory

::: {.table-small}
| Term | Plain-English meaning |
|---|---|
| **RP2350 / RP2350A / RP2350B** | Raspberry Pi’s microcontroller family with both Arm Cortex-M33 and RISC-V Hazard3 cores. RP2350A is the Pico 2 variant (4 MB Flash); RP2350B is the larger variant used on the PiZero and WeAct boards (16 MB Flash). |
| **RP2350-PiZero** | The Waveshare RP2350B board used by `cortex-m33-pico2`: 250 MHz, 16 MB QSPI Flash, 8 MB PSRAM, microSD slot, no hardware MMU. |
| **Pico 2 / WeAct RP2350B** | The two boards supported by the no-PSRAM tree (`PICO2/mmu-pico2`): 4 MB Flash on Pico 2, 16 MB Flash on WeAct; neither has PSRAM. |
| **RP2350-UnixMixt** | The name of this small Unix-like OS and its project family. |
| **SRAM** | Fast on-chip memory (520 KB). Holds the OS, Soft-TLBs, 4 KB page frames, process descriptors, stacks, and heaps. |
| **PSRAM** | External pseudo-static RAM (8 MB on the PiZero). Holds page tables, app Cache Data, library windows, the PSRAM heap, and the fast swap tier. Absent on no-PSRAM boards. |
| **QSPI Flash** | 16 MB of Quad-SPI non-volatile memory. Holds the kernel, the 12 MB Flash app store, and all executable code (XIP). |
| **microSD card** | FAT32 storage for `.elf` apps and `.lib` libraries, plus a raw partition used as the 1 GB cold-swap tier. |
| **MMU (Memory Management Unit)** | Hardware that translates virtual addresses to physical addresses and enforces page permissions. The RP2350 has none, so this project implements the effect in software. |
| **MPU (Memory Protection Unit)** | Arm hardware that checks permissions on address ranges but does **not** translate addresses. `libtlb_smmu` uses it to make the VRAM window fault on every access. |
| **PMP (Physical Memory Protection)** | The RISC-V equivalent of the MPU: a table of allowed/denied physical ranges, also without address translation. |
| **Soft-MMU / `libtlb_smmu`** | The software memory-management layer: a hardware permission trap catches accesses, a per-process translation structure finds the real page, and the handler emulates the access. |
| **VMEM / VRAM** | The 256 MB virtual window at `0x60000000`–`0x6FFFFFFF` seen by every process. Each process has a private view, plus a 1 MB shared region. **No-PSRAM:** a 32 MB window. |
| **Global SHM** | The top 1 MB of VMEM (`0x6FF00000`–`0x6FFFFFFF`; **no-PSRAM:** `0x61F00000`), mapped globally so processes can share memory on purpose. |
| **Fixed shared-library window** | A reserved piece of VMEM for globally shared library data: 15 MB at `0x6F000000`–`0x6FEFFFFF` (library data starts at `0x6F001000`). **No-PSRAM:** 4 MB at `0x61B00000`, data at `0x61B01000+`. |
| **Trap / fault** | An exception raised when the CPU is not allowed to perform an access (or when a translation is missing). The OS handler catches it and either resolves or refuses it. |
| **Emulation (of a load/store)** | Decoding the instruction that caused a fault, carrying out the equivalent read or write in software on the real page frame, then resuming after the instruction. |
| **Page** | The 4 KB unit in which virtual memory is mapped, allocated, copied, swapped, and protected. |
| **SRAM frame** | One physical 4 KB SRAM slot that holds a virtual-memory page while it is resident. |
| **Arena / SRAM pool** | The common SRAM budget shared between TLB page frames and the process pool (stacks, heaps, descriptors); the TLB always keeps at least a 64 KB floor. |
| **Soft-TLB** | A small per-core lookup cache (32 entries, 2-way) of recent `(ASID, VPN) → frame + permissions` translations. A hit avoids walking page tables; a miss walks them. |
| **TLB (Translation Lookaside Buffer)** | The generic name for a translation cache. This project’s TLB is in software, tagged with the process ASID. |
| **ASID (Address Space Identifier)** | A 16-bit tag that says which process an address space or TLB entry belongs to. It lets the OS switch processes without flushing the whole Soft-TLB. |
| **IPI / TLB shootdown** | An **inter-processor interrupt** used by conventional SMP kernels to tell another core to invalidate a TLB entry. Here the two cores share SRAM, so a page-table update walks and clears stale Soft-TLB entries in both cores directly — **zero-IPI shootdown**. |
| **VPN (Virtual Page Number)** | The page-sized index of a virtual address (the address divided by 4 KB); together with the ASID it identifies a Soft-TLB entry. |
| **Page table / L1 / L2 table / PTE** | The data structure that maps virtual pages to frames. It is two-level and built on demand: an L1 directory points to 2 KB L2 tables, each containing 8-byte PTE (page-table entry) records. PSRAM tree: L2 tables come from a 512 KB PSRAM pool. **No-PSRAM:** 48 × 2 KB tables (96 KB) live in SRAM. |
| **VMA (Virtual Memory Area)** | A descriptor for a contiguous virtual range with its permissions and backing source (for example a file, zero-filled memory, or a fixed library template). |
| **Demand paging** | Allocating L2 tables, PTEs, and SRAM frames only when a page is first touched, instead of reserving everything up front. |
| **Resident / page-in / eviction** | A page is **resident** when it sits in an SRAM frame; **page-in** loads it on demand; **eviction** moves a cold page out to swap so its frame can be reused. |
| **Swap / PSRAM swap / SD cold swap** | Backup storage for non-resident pages. The PSRAM tier (5.5 / 6.5 MB) is fast (about 55/45 MB/s); the microSD tier (1 GB) is the slow last resort. **No-PSRAM:** only the SD tier exists. |
| **Clock-LRU** | The eviction policy: a clock/second-chance sweep around the pages (LRU = least recently used) that gives recently used pages another chance before choosing a victim. |
| **Cache Data / PSRAM app area** | The 512 KB PSRAM area holding cached apps’ writable globals and Stream-link workspaces. **No-PSRAM:** a 24 KB SRAM cache-globals region instead. |
| **Library window (PSRAM)** | A 64 KB PSRAM block, allocated to one process on demand (eight are pooled), holding the writable data of the per-slot libraries that process uses. **No-PSRAM:** absent. |
| **PSRAM heap** | 1 MB of PSRAM after the library windows where native/guest heaps grow when the SRAM pool is full. **No-PSRAM:** absent (no PSRAM heap). |
| **XIP (eXecute In Place)** | Running code directly from its non-volatile storage (here, QSPI Flash) instead of copying it to RAM first. All code in this OS is XIP. |
| **`.rodata`** | The read-only data section of a program: constants, strings, and tables. It stays in Flash next to the code and is read directly over XIP, never copied into VMEM. |
:::

### OS, processes, and guests

::: {.table-small}
| Term | Plain-English meaning |
|---|---|
| **µOS++ IIIe SMP** | The small C++ RTOS underneath the project, extended for symmetric multiprocessing (SMP: using both cores as equal CPUs). |
| **Root (ARM root / RISC-V root)** | The processor architecture the firmware image boots natively: an ARM root runs Cortex-M33 code, a RISC-V root runs Hazard3 code. |
| **Core 0 / Core 1** | Core 0 runs the root OS, shell, loader, Soft-MMU, and guest proxy. Core 1 runs a native app thread, or is switched to the other ISA to host a guest supervisor. |
| **Native app** | An app compiled for the root’s instruction set; it runs as an ordinary µOS++ thread on either core. |
| **Guest app** | An app compiled for the *other* instruction set; it runs on Core 1 under a tiny supervisor while Core 0 serves its needs. |
| **Supervisor (`rv_sup` / `arm_sup`)** | The small guest-side runtime loaded on Core 1: `rv_sup` for RISC-V guests on an ARM root, `arm_sup` for ARM guests on a RISC-V root. It handles traps and carries the guest’s C/C++ runtime. |
| **`ARCHSEL`** | The RP2350 hardware control that selects which instruction set a core executes. Core 1 is switched through it when a guest starts or finishes. |
| **Mailbox** | A 1 KB block of SRAM at `0x2007F000` shared by the two cores: task slots, arguments, and requests/results between Core 1 and Core 0. |
| **Guest task / mailbox task** | A slot in the mailbox representing one guest process on Core 1 (6 by default; **no-PSRAM:** 3 on Pico 2, 5 on WeAct). Guest tasks are independent of process-slot numbers. |
| **`guest-proxy`** | The Core 0 thread that performs a guest’s system calls and VMEM accesses on its behalf, using the guest’s own address space and page tables. |
| **RPC (Remote Procedure Call)** | A request from one core to another: the guest asks, the mailbox carries the request, and Core 0’s `guest-proxy` executes it and returns the result. |
| **Process / process slot** | A running program and its logical admission slot (up to 16 descriptors). A slot is not a fixed partition: the OS allocates the descriptor, stacks, heap, page tables, and optional library window needed at that moment. **No-PSRAM:** live admission is capped at 3 processes on Pico 2 and 5 on WeAct. |
| **`max_procs`** | The optional cap on simultaneous processes (default `0` = no cap; OS admits until resources run out, up to 16 logical slots). **No-PSRAM:** capped at 3 on Pico 2 or 5 on WeAct. |
| **Process descriptor** | The OS’s bookkeeping record for one process (state, address-space pointer, stack/heap limits, cache references), allocated from the SRAM pool. |
| **Thread** | A schedulable flow of execution inside a native process; several threads can share the process’s memory. Guest apps do not get the full native thread model. |
| **System call / `libunix`** | A request from an app to the OS (file I/O, memory, spawning, time, etc.), exposed through a roughly 30-entry C library called `libunix`. |
| **Shell** | The interactive command prompt on the UART: run programs (`exec`, `spawn`), inspect them (`ps`, `free`, `lib`), wait for them, kill them, and operate on FAT32 files. |
| **UART / `mux.py`** | The serial port used for console I/O, and the host-side tool that multiplexes it into separate terminal windows (up to eight apps plus the shell) over one wire. |
| **User mode / `exec -u`** | An unprivileged hardware mode for native apps and guests (MPU on ARM, PMP on RISC-V). The app is fenced off from OS memory and devices, and the pointers it passes to the OS are checked; apps run privileged unless started with `-u`. |
| **POSIX shim / host gate** | POSIX is the standard portable Unix API. A small compatibility layer lets the same app and library sources compile and run as normal Linux programs, so logic can be tested on a PC before flashing. |
| **Exceptions / RTTI** | Standard C++ features — throwing/catching errors and runtime type information. Both roots and both guest supervisors carry the runtime support needed for them. |
| **FAT32** | The file system on the microSD card’s first partition, where app `.elf` and library `.lib` files live. |
:::

### Build, linking, libraries, and storage

::: {.table-small}
| Term | Plain-English meaning |
|---|---|
| **ELF / `ET_REL`** | The standard executable/object file format, and its “relocatable object” type: code and data with **symbol and relocation records**, not final absolute addresses. Apps and libraries start life as `ET_REL` files. |
| **`.elf` / `.lib`** | File suffixes used by the project: `.elf` is a runnable app (with a `main`), `.lib` is a passive library (no startup code or `main`). Both are ELF relocatable objects. |
| **Symbol / undefined symbol** | A named function or variable. An **undefined symbol** is a name the app or library uses but does not define; `exec` uses those names to discover which `.lib` files are needed. |
| **Relocation** | The act of filling a placeholder or instruction with the real address of a symbol (plus any constant offset, the **addend**), once the loader knows where code and data will live. |
| **Symbol resolution** | Deciding which definition supplies an undefined name — here by scanning `.lib` files and the resident export tables. |
| **Addend** | A constant attached to a relocation (for example `12` in “address of `&array[3]`”); the loader adds it to the resolved symbol address before writing the result. |
| **SCL / `scl::reloc`** | The patched relocating-loader library the OS uses at `exec` time to measure, lay out, resolve, and patch ELF code and data for ARM and RISC-V. |
| **Non-PIC / PIC** | **Position-independent code** can run at any address and normally reaches data through an indirection table; **non-PIC** uses addresses fixed when linked. This project uses non-PIC code to avoid that overhead, and makes shared libraries work with fixed addresses instead. |
| **GOT / PLT** | The **Global Offset Table** and **Procedure Linkage Table** used by conventional PIC shared libraries to redirect data and function calls. The project’s shared libraries have neither. |
| **Streamed linking** | Relocating app/library code straight from the SD-card stream into the Flash app store through a 4 KB sector buffer, without having to hold the whole file in RAM. |
| **Flash app store** | The 12 MB region at `0x10400000`–`0x10FFFFFF` (PSRAM tree) holding linked app/library code and exports. **No-PSRAM:** 1 MB on Pico 2, 12 MB on WeAct. |
| **Extent** | One contiguous, 4 KB-aligned region in the Flash app store that holds one cached object (an app, a library file, a linked unit, or a data file). |
| **App cache / cache hit / eviction** | A linked Flash copy is reused on the next `exec` (a **cache hit**). When the store is full, the oldest unused entries are **evicted** first. |
| **Power-cut-safe transaction / CRC** | A **CRC** (cyclic redundancy check) is a checksum used to detect corrupted sectors. Flash writes are CRC-verified and the directory entry is committed last, so a reset during linking leaves either the old entry or the complete new one, never a half-written one. |
| **Import graph / closure / unit** | The graph of “library A needs symbol from B”. The **closure** is every library reachable from the app’s undefined symbols. Mutually dependent libraries are collapsed into one atomic **unit** so they are always loaded together. |
| **Per-app library (`FK_APP`)** | A library that imports app-specific symbols (callbacks) or depends on one; it is linked into the app’s Flash extent, and its writable data lives in the app’s Cache Data block. |
| **Per-slot library (`FK_LIBUNIT`)** | A normal self-contained library linked once per process slot and shared by apps running in that slot; its globals live in the slot’s 64 KB PSRAM library window. **No-PSRAM:** this path does not exist. |
| **Global fixed-VA library (`FK_LIBSHARE`)** | A self-contained library with one Flash XIP code copy per ISA for all slots; its writable data lives at a fixed virtual address and is mapped copy-on-write per process. |
| **`.unix_share` marker** | A non-empty ELF section placed in a library source file to opt it into the global fixed-VA path. All libraries in its dependency unit must carry it, and it must not import app symbols. |
| **Fixed VA / `share_va`** | The virtual address chosen for a global library’s data (for example `0x6F001000`), the same in every process; only the physical page behind it differs. |
| **Copy-on-write (CoW)** | A mapping that initially shares a read-only source (the Flash template). The first read copies the page into a private frame; the first write marks it writable and private, so writes never leak to other processes or to the template. |
| **Flash template** | The read-only, page-aligned initial image of a global library’s writable data stored in its Flash extent (for example `s_base = 7`). Every process’s CoW page starts from it; it is never modified. |
| **`__unix_sys` page** | The fixed page at `0x6F000000` (**no-PSRAM:** `0x61B00000`) that holds each process’s private pointer to its OS/supervisor API table, so a globally linked library can call the OS at one fixed address. |
| **`shc` / `cppsh`** | The project’s test fixtures for globally shared libraries: `shc` is a C library with private state `s_base = 7`; `cppsh` is a C++ library with a constructor, vtable, and `new`. |
| **VMEM APIs** | The calls apps use to reach virtual memory: `mmap` (POSIX-style mapping), `sys_vmalloc` / `sys_vread` / `sys_vwrite` (explicit virtual-memory helpers), `.vram_bss` (large zero-filled section), and large `new[]`. |
| **`libc` / newlib** | The standard C library. In this build it is one `.lib` per ISA (`libc-arm.lib`, `libc-riscv.lib`), using the fast per-slot path. |
| **No-PSRAM (`PICO2/mmu-pico2`)** | The sibling build with PSRAM support compiled out: 32 MB VMEM window, SRAM page tables, no PSRAM swap/heap/Cache Data, 24 KB SRAM globals, 4 MB fixed-VA window, and no per-slot library windows. |
:::
