---
title: "Code-VMEM-SMMU: demand-paged executable code with swap alongside the data TLB/SMMU"
subtitle: "Analysis and design for a code extension mechanism on the Waveshare RP2350-PiZero (RP2350B, 16 MB Flash, 8 MB PSRAM, 520 KB SRAM)"
date: "21 December 2026"
---

# How to read this document

This is primarily an analysis and design document; Section 3.1.3.1 and
Section 11 record the implementation completed on this branch. It asks a
deliberately hard question:

> The existing `libtlb_smmu` gives processes **virtual data memory** in the
> 256 MB window `0x60000000`–`0x6FFFFFFF`: a software TLB, two-level page
> tables, SRAM frames, PSRAM fast swap and SD cold swap, fallback,
> copy-on-write, and Linux-like `mmap` semantics. Can the same tree also
> get **virtual code memory with swap — “SMMU for code”**?

The short verdict is in Section 1. The rest of the document explains the
hardware reasons, compares the realistic architectures, gives a concrete
recommended design and a phased implementation/test plan.

This document targets the **Waveshare RP2350-PiZero** tree in
`micro-os-tlb-smmu-code-reloc-dyn` (a copy of
`micro-os-tlb-smmu-elf-opt-dyn-share-stream_reloc`).
For a plain-English guide to code paging, normal big apps and how overlay
windows help big apps, see
[`docs/code_vmem_plain_english.md`](docs/code_vmem_plain_english.md).

- RP2350B, 250 MHz, 2 CPU sockets (Cortex-M33 or Hazard3 RISC-V per socket);
- 520 KB SRAM (`0x20000000`–`0x20081FFF`);
- 16 MB QSPI Flash (`0x10000000`);
- 8 MB QSPI PSRAM (APS6404), cached alias `0x11000000`–`0x117FFFFF`,
  uncached/DMA alias `0x15000000`–`0x157FFFFF`, QMI auto-tuned to 125 MHz;
- 12 MB flash app store at `0x10400000`–`0x10FFFFFF`;
- PSRAM layout (arena off baseline, `code_arena_kb = 0`; the current
  `os_config.json` enables `512` = 128 pages, shifting swap to 5.0/6.0 MB):
  512 KB L2 table
  pool, 512 KB app area, 512 KB library windows, 1 MB ARM heap, then
  5.5 MiB ARM / 6.5 MiB RISC-V nominal fast-swap tier (minus the 32 KiB
  top swap bitmap; 1,400 / 1,656 usable 4 KB slots). Setting
  `code_arena_kb > 0` inserts the executable arena and its descriptor
  metadata before the swap tier (the metadata still includes a 4 KB PSRAM
  staging slot; active page-in staging uses a 4 KB SRAM buffer);
- the existing data-SMMU virtual window, page tables, Soft-TLB and POSIX
  VM/SHM APIs described in `scl-tlb-smmu-synt.md`.

All concrete integration points below refer to the current code:
`tlb_smmu/src/tlb_core.c`, `tlb_vma.c`, `tlb_shm.c`, `tlb_mpu.c`,
`tlb_pmp_rv.c`, `tlb_fault_m33.S`, `tlb_emulate.c`, `tlb_emulate_rv.c`,
`tlb_smmu/src/ports/rp2350_uos_smp*.cpp`, `tlb_smmu/src/ports/flash_rp2350.cpp`,
`tests/rp2350-unix-lite/main.cpp`, the SCL streamed loader patch 0007, and
`PIC.md`.

> **In plain English — what “code VMEM” would mean.**
> Today, a program's **data** can live in fake addresses (`0x60000000` and
> up). The CPU traps on every data access; the OS looks in its page tables,
> finds the real 4 KB SRAM frame (or swaps the page in from PSRAM/SD), does
> the load/store for the program, and resumes. A program's **code** does
> not work that way: the CPU fetches instructions directly from the
> instruction's real address (in Flash, PSRAM or SRAM), and it must
> actually be there to execute. A “code SMMU” would make code pages
> movable, demand-loaded, evictable and swappable just like data pages.
> The hard part is that the RP2350's MPU/PMP checks permissions on
> **physical** addresses; it does not translate the address the instruction
> fetch asks for. So a code-virtual-memory design cannot simply reuse the
> data-page trick. This document shows what is actually possible.

# 1. Executive verdict

## 1.1 The two-sentence answer

**A transparent hardware-translated code virtual address space (any PC in
a large address range mapping to arbitrary physical code frames) is not
possible on the RP2350**: the Cortex-M33 MPU/PMSAv8 and Hazard3 PMP are
physical-address *permission* checks, not MMUs, and they have no
translation lookaside buffer or page-table walker for instruction fetch.
**A practical code-extension/demand-paging mechanism is possible**, but it
has a different shape from the data SMMU: executable pages must live at
their **real physical addresses**, so the design uses

1. an **executable physical code arena** in cached PSRAM (or SRAM),
2. **software fault markers** (a repeated `UDF`/illegal-instruction pattern)
   written into non-resident pages,
3. a **code page table/LRU** and a **trap handler** that detects faults at
   the faulting PC, copies the missing page into that **same** address,
   cleans/invalidates the instruction/XIP cache, and returns to retry the
   same instruction,
4. a **backing store** (flash app-store extent, SD code archive, or PSRAM
   code cache) that supplies clean read-only code pages without needing
   writeback.

That gives **native-speed execution inside a resident page**, **demand
loading** and **lazy code fetching/eviction**, but only works transparently
while **every logical code page has its own fixed physical address inside
the arena**. If total code is larger than the arena address range, one
must either (a) use an explicit overlay/slot ABI with relocatable code and
call veneers, or (b) use a bytecode/JIT layer whose bytecode pages are
ordinary data in the existing data SMMU and whose hot blocks are JITted
into the executable arena. Simply “copying the SMMU page tables to a code
window” cannot work: a PC in the VRAM window would point at an address
where no physical executable memory exists.

> **In plain English — why data paging and code paging are different.**
> For data, the CPU is about to read/write an address; the OS is allowed to
> catch that, do the read/write in software against a different RAM frame,
> and pretend it happened. For code, the CPU is about to **execute** the
> bytes at that address. There is no “pretend execute”: the bytes must be
> at a real executable physical address. If you move the bytes somewhere
> else and simply point the PC there, only intra-page `PC`-relative
> references that move with the page still work; cross-page branches and
> literals, absolute function pointers, return addresses, vtables and
> unwind tables still refer to the old addresses, so a naive redirect
> breaks the program. That is the central constraint of this whole design.

## 1.2 Feasible designs at a glance

| Level | Mechanism | True code extension beyond arena? | Native speed? | ABI/toolchain change | Recommendation |
|---|---|---|---:|---|---|
| 0 | **Existing** Flash XIP 12 MB app store + SRAM pool / PSRAM fallback | Flash XIP extends code up to 12 MB; no code swap | Yes (XIP cache misses) | None | Keep as default |
| 1 | **Executable code arena + repeated trap-stub pages + code page table** (identity physical addresses, lazy page-in from backing store) | **No** beyond arena address range; yes vs resident RAM/startup I/O; clean page cache, no dirty writeback | Yes (trap once per missing page) | Linker/SCL target-base + 3-way code/rodata/data split + page-boundary packing; no per-instruction ABI change | **Recommended MVP** |
| 2A | **Overlay slots at fixed addresses** + explicit overlay manager | **Yes**, arbitrarily larger than arena; pages linked per slot address, multiple overlay images share a slot address | Yes inside overlay | App/linker overlays + explicit switch API; no transparent function pointers | Good engineering path for huge segmented apps |
| 2B | **Relocatable/PIC code pages + software code TLB + gates/veneers + call-stack pinning** | **Yes** | Yes inside page; gate/pin overhead | Major compiler/linker/ABI work; function pointers/gates, returns/pinning, unwind/C++ runtime | Research-grade; only with a new opt-in ABI |
| 3 | **Bytecode/VM code in existing data SMMU** (+ optional JIT hot blocks into Level-1 arena) | **Yes** (code is data in VRAM; existing TLB/SMMU swaps it) | No (interpreter 10–100× slower; JIT hot blocks native) | New compiler target/VM; JIT writeback if self-modifying | Best “unbounded code over existing SMMU” route |
| 4 | **Full instruction-fetch emulator** (whole code window XN/no-X; handler decodes/emulates every instruction) | Theoretically yes | No (trap and software decode per instruction; ~1000× slower) | Full Thumb-2/FPU + RV32IMAC emulator; exceptions/atomics | Reject except for tiny/debug/teaching |

## 1.3 Recommended direction

Start with **Level 1** as a small, measurable prototype on the Waveshare
board, then decide whether the real demand is:

- **lazy loading/faster code cache** (code already fits a code arena):
  Level 1 is enough, and can be integrated with the current SCL flash
  app-store loader;
- **actually executing a code image larger than the executable PSRAM
  arena**: design an explicit overlay API (Level 2A) first, because it is
  honest, testable, and needs no whole-compiler rewrite; only then
  consider a fully transparent relocatable-code ABI (Level 2B);
- **arbitrarily large / untrusted portable code**: a bytecode VM (Level 3)
  naturally uses the existing data SMMU/TLB/swap for its code pages; JIT
  hot blocks can be emitted into the Level-1 executable arena.

Do **not** attempt to make the existing non-PIC `ET_REL` apps run
transparently out of a VRAM window or through arbitrary code-slot
remapping: it violates the RP2350 memory model and would require a full
CPU emulator or a new code ABI.

# 2. What exists today, and the exact hardware constraints

## 2.1 Existing data SMMU in one page

```text
process virtual address (0x60000000..0x6FFFFFFF, 256 MB)
        │  hardware MPU/PMP marks whole window no-access / XN
        ▼
MemManage / Load/Store access fault  (data access only)
        │  handler decodes instruction, gets VA + size + value
        ▼
Soft-TLB (32 entries/core, ASID-tagged) ──miss──► L1/L2 page tables (PSRAM 512 KB)
        │ hit                                      │
        ▼                                          ▼
4 KB SRAM frame in shared arena ◄──── page-in ◄── PSRAM fast swap (DMA uncached)
        │                                          │ or
        └─ emulated load/store, advance PC ◄────── SD Partition 2 cold swap
```

Key existing facts relevant to a code design:

- **Data virtual window:** 256 MB at `0x60000000`–`0x6FFFFFFF`; top 15 MB
  `0x6F000000`–`0x6FEFFFFF` is the fixed-VA shared-library data window;
  top 1 MB `0x6FF00000`–`0x6FFFFFFF` is global named SHM.
- **Trap hardware:** ARM uses two overlapping ARMv8-M MPU regions with
  `XN=1, AP=00`; RISC-V uses two locked M-mode NAPOT PMP entries, entry 0
  denying the window and entry 1 allowing all. The hardware checks
  **physical addresses**; there is no page-table walker.
- **Page tables:** 256 × 2 KB tables in PSRAM (512 KB, `0x11000000`),
  allocated on demand; L1/L2/VMA all use the same 2 KB table pool.
- **Soft-TLB:** 16 sets × 2 ways = 32 entries per core, ASID-tagged; hit
  about 2.1 µs; two-level walk about 4 µs. This caches **data** mappings
  only.
- **Page data:** always a 4 KB SRAM frame while resident. Dirty victims go
  to PSRAM fast swap (DMA channel 0 via the uncached alias), then SD raw
  Partition 2. Code **never** executes from this window (MPU XN / PMP
  no-X) and there is no physical SRAM at `0x60000000`.
- **Existing code placement:**
  - cached app code streams into the **12 MB flash app store** at
    `0x10400000` with SCL patch 0007 and runs **XIP** from Flash;
  - fallback code can be loaded into the first 256 KB of the PSRAM app
    area (`0x11080000`) and run from the cached PSRAM alias, or into the
    SRAM pool (`UNIX_CODE_IN_SRAM`);
  - `.unix_share` library code runs from its `FK_LIBSHARE` flash extent,
    while its writable data uses private CoW VRAM pages at
    `0x61B00000`–`0x61EFFFFF` — a good example that data can be at a
    fixed virtual address but code still runs from its **real Flash
    address**.
- **Flash writer / XIP-off constraint:** while Flash is erased/programmed,
  XIP is off, interrupts on Core 0 are off, and **PSRAM is inaccessible**
  (the QMI is in direct mode/restoring state); Core 1 is parked. Any code
  executed in that interval must be in SRAM/ROM. A PSRAM code arena cannot
  be used by the flash writer or by handlers invoked during XIP-off.
- **Cache maintenance:** Flash/PSRAM share the 16 KB XIP cache. Existing
  `xip_cache_clean_invalidate(addr, len)` writes RP2350 maintenance-window
  operations (`0x18000000 + offset`, op 3 = clean by address, op 2 =
  invalidate by address) and is used before Flash writes; barriers
  `dsb/isb` (ARM) or `fence.i` (RISC-V) are required around code changes.

> **In plain English — the existing “SMMU” is really a data-access
> emulator, not an MMU.**
> The name is historical: the hardware only stops forbidden accesses and
> jumps to a C handler. The C handler then manually looks up a page,
> finds an SRAM frame, performs the load/store itself, and resumes. For
> code, there is no C-level “perform the fetch itself” that keeps native
> speed: if the handler fetched the instruction and executed it in C, that
> would be an interpreter. For native code, the instruction must execute
> directly from some real memory address. The whole design follows from
> that difference.

## 2.2 What the RP2350 can and cannot execute

| Physical range | Memory | Executable? | Notes |
|---|---|---|---|
| `0x10000000`–`0x10FFFFFF` | QSPI Flash (XIP) | **Yes** | Current kernel/app code; 16 KB XIP cache; writes need sector erase, XIP-off protocol |
| `0x11000000`–`0x117FFFFF` | QSPI PSRAM cached alias | **Yes** (fallback apps already run there) | Needs cache clean/invalidate after code writes; shares 16 KB cache with Flash and PSRAM data |
| `0x15000000`–`0x157FFFFF` | QSPI PSRAM uncached alias | Possible but slow; **avoid for execution** | Same physical chip as cached alias; use for DMA/uncached data only |
| `0x20000000`–`0x2007FFFF` | SRAM (lower 512 KB) | **Yes** | Fastest code memory; scarce (arena/tables/heap/stacks) |
| `0x20080000`–`0x20081FFF` | top 8 KB SRAM | unused by linker map | Could be reserved for a tiny resident trampoline/stub area if needed |
| `0x60000000`–`0x6FFFFFFF` | VRAM virtual window | **No** | MPU XN / PMP no-X; no physical memory at those addresses; code must never execute there |
| peripherals / ROM | — | No | Not code storage |

**Evidence already in the tree.** The upstream `psram-exec` fixtures
(`tests/platforms/cortexm-pico2-pizero/tests/psram-exec` and
`tests/platforms/riscv-pico2-rp2350b-psram/tests/psram-exec` in the
xPack `micro-os-plus-iii` tree) load two self-contained ARM or RISC-V
apps into cached PSRAM at `0x11000000` / `0x11400000` and execute them.
Their notes document three practical fixes that carry directly into this
design: (1) after writing code to cached PSRAM, clean and invalidate the
XIP cache over the code range using the maintenance window
(`op 3 = clean`, `op 2 = invalidate`, per 8-byte line) and barriers;
(2) stage Flash-to-PSRAM copies through an SRAM buffer so the QMI Flash
and PSRAM windows are never driven interleaved; and (3) run QMI M1 at
full speed for dense instruction fetch. Those tests prove that cached
PSRAM is executable and establish the proven load/cache-maintenance
recipe, but they do not yet exercise trap-stub paging, the Waveshare
PiZero OS integration, or two-core page-in races.

> **In plain English — executable memory is a physical place.**
> You can put code in Flash, SRAM, or cached PSRAM because those address
> ranges have real memory behind them. `0x60000000` is only a *number*
> that the data SMMU recognizes and emulates for loads/stores; there is no
> memory chip there to fetch instructions from. A code-page scheme
> therefore has to choose one of the real executable memories as its
> “executable arena”.

## 2.3 Hardware trap capabilities relevant to code faults

Three different hardware fault mechanisms can be considered; they behave
differently:

| Mechanism | Trigger | What the CPU tells the handler | Can it resume the same PC? |
|---|---|---|---|
| **Instruction access fault / XN** (ARM MemManage `IACCVIOL`; RISC-V instruction access fault `mcause=1`) | Fetch from an address marked no-execute by MPU/PMP | Faulting PC | Yes, if the handler makes that same address executable; **cannot** map a different physical page because MPU/PMP has no translation |
| **Undefined/illegal instruction** (ARM UsageFault `UNDEFINSTR`, Thumb `UDF`; RISC-V illegal instruction `mcause=2`, or breakpoint `mcause=3` if using `C.EBREAK`) | Executing a trap opcode from an **executable** address | Faulting PC (stacked PC / `mepc`) | Yes, after replacing the bytes at that same address and flushing instruction cache |
| **Full software interpreter** | Fetch fault on every instruction in a no-execute window | Faulting PC | Only by emulating the entire ISA in software; not native execution |

The **repeated illegal-instruction pattern** (middle row) is the key to
the practical design: it does not require per-page MPU/PMP region entries
(the MPU and PMP have only a small fixed number of regions/entries, and
RISC-V PMP entry 1 currently allows everything, masking higher entries
unless the priority layout is changed). Every 2-byte-aligned location in
an evicted code page contains a 2-byte trap opcode, so instruction fetch
at **any legal offset** traps with the exact PC. A page is “executable”
physically the whole time; only its contents decide whether real code or
a trap marker is there.

> **In plain English — why put a trap instruction in each missing page
> instead of using MPU/PMP “no-execute” bits.**
> An MPU/PMP has only a handful of regions/entries, while a code arena can
> have hundreds of 4 KB pages. You could not give each page its own
> permission entry. Instead, keep the whole arena executable, and when a
> page is not loaded, fill its 4 KB with tiny “illegal instruction” markers
> instead of real code. If execution enters that page at any offset, it
> immediately hits the marker and traps to the OS. The OS loads the real
> code into the **same address**, clears the CPU's instruction cache, and
> returns to retry the same instruction. No page-table translation is
> needed because the address never changed.

## 2.4 Trap opcode pattern and page alignment

For the pattern to trap at **any** instruction offset, it must be repeated
at the smallest instruction alignment:

- **ARM Thumb:** instructions are at least 2 bytes and halfword-aligned. Fill
  each 2-byte halfword with `0xDExx` (`UDF` / permanently undefined Thumb
  instruction; e.g. `0xDE00`). At any even PC, the first halfword is
  `0xDE00`, decoded as a 16-bit UDF, and raises UsageFault `UNDEFINSTR`.
  Enable `SCB_SHCSR.USGFAULTENA` and route the UsageFault vector to the
  code fault dispatcher.
- **RISC-V (RV32IMAC, compressed C enabled):** instructions can start at
  any 2-byte boundary. Fill each halfword with a 16-bit trapping encoding:
  prefer a reserved/illegal compressed encoding such as `0x0000`
  (`C.ADDI4SPN` with zero immediate is reserved/illegal) or `0x9002`
  (`C.EBREAK`, breakpoint exception `mcause=3`). Verify on Hazard3 whether
  `C.EBREAK` is delivered to M-mode trap handler or caught by the debug
  module; `0x0000` (illegal instruction `mcause=2`) is usually simpler.
  Handler leaves `mepc` unchanged so `mret` retries the same PC.

**Critical page-boundary rule.** A multi-byte instruction must never span
two 4 KB pages:

- RISC-V: 32-bit instructions are 4-byte aligned and a 4 KB boundary is
  4-byte aligned, so a 4-byte instruction cannot straddle a boundary;
  16-bit compressed instructions fit in the last 2 bytes. This is naturally
  safe.
- ARM Thumb-2: 32-bit instructions are only halfword-aligned (2-byte), so a
  32-bit instruction can start at offset `0xFFE` and its second halfword
  would come from the next page. If the next page contains `0xDE00` trap
  markers, the CPU might combine a real first halfword with a marker
  halfword into a bogus instruction instead of faulting cleanly. Therefore
  a paged-code linker/packer must **pad/instrument page boundaries so no
  instruction crosses** (insert a 16-bit NOP before the boundary when the
  next instruction would straddle; this requires an instruction-length
  layout pass, or page-aligning code units/functions if acceptable).
- Similarly, **read-only data (`.rodata`, literal pools, string constants,
  jump tables, `.ARM.exidx`, `.eh_frame`) must not share a replaceable
  code page** with mutable/non-resident text. A data load from a page that
  happens to contain trap markers does **not** raise an instruction-fetch
  fault; it would silently read `0xDE00`/`0x9002` garbage. The code layout
  must separate:
  - **RX text pages** (replaceable, trap-stubbed), from
  - **R read-only data/unwind tables** (never overwritten; stay in Flash
    XIP or fixed PSRAM), and
  - **RW data** (existing Cache Data / fixed-VA VRAM / SRAM).
  On ARM, GCC literal pools embedded in `.text` must either be kept in the
  same code page as every instruction that references them (enforce with
  the packer) or moved to the fixed `.rodata` region via a relocation-aware
  build.

> **In plain English — why “page boundary” and “rodata” need care.**
> A trap page is fine only if the CPU cannot start executing a valid
> multi-byte instruction in the last bytes of the previous page and finish
> it in the trap page, and if no program reads constants out of a trap
> page. So the loader must treat **code pages** and **constant/data pages**
> separately, and must ensure instructions fit wholly inside one code page.
> This is a loader/linker rule, not a hardware feature; without it a page
> fault could execute garbage instead of trapping cleanly.

# 3. Architecture options in detail

## 3.1 Level 1 — Executable code arena with trap-stub demand paging

### 3.1.1 Concept

Reserve a physical **code arena** in cached PSRAM (or a small part in
SRAM), aligned and sized as a whole number of 4 KB code pages. Every app
code page that will execute from the arena has a fixed address:

```text
code_arena_base + page_index * 4096      (page_index 0 .. N-1)
```

At `exec`, the loader links the app's **RX text** for the arena addresses
and puts the page images in a **backing store** (flash app extent, PSRAM
code store, or SD code archive). The arena pages initially contain the
trap pattern (or are loaded on demand). When the first instruction is
fetched from page `i`:

1. the CPU executes the trap opcode at `code_arena_base + i*4096 + offset`;
2. the UsageFault / illegal-instruction handler recognizes PC in the code
   arena;
3. it looks up `code_page[i]` (fixed slot, owner, backing location,
   state, pin/active flags);
4. it copies the 4 KB backing page into the **same** physical address;
5. it cleans/invalidates the XIP/instruction cache lines for that 4 KB
   range and executes instruction synchronization barriers;
6. it returns from the exception to the **same PC**; the CPU refetches the
   real instruction and executes it natively.

Because `code_page[i]` is permanently associated with physical slot `i`,
returning to the same PC later after page eviction simply traps again and
reloads the same logical page into the same slot. There is **no address
translation** and **no per-instruction trap** while the page is resident.

> **In plain English — what “fixed slot” buys.**
> If every code page always lives at its own address, a return address or
> function pointer stays valid forever: it points to that page's fixed
> address. Evicting the page leaves trap markers there; the next fetch
> automatically reloads the same page at the same address. No function
> pointers, return addresses, PC-relative literals or branch offsets need
> to change. That is why this is the lowest-risk design.

### 3.1.2 What Level 1 can and cannot do

| Question | Level 1 answer |
|---|---|
| Can code be loaded lazily from SD/PSRAM/Flash on first fetch? | **Yes** |
| Can a code page be evicted and later faulted back in at the same address? | **Yes** (content evicted; address stays) |
| Does eviction free address space or physical memory for a **different** logical code page? | **No** in the transparent identity model: physical slot `i` belongs to the same logical page while the process lives; to let another logical page use that address requires relocation/PIC (Level 2) |
| Maximum total executable code in arena | **Arena size** (e.g. 512 KB–1 MB in PSRAM, or more if carved); plus code in Flash XIP for static/hot paths if mixed |
| Native speed inside a resident page? | **Yes**, normal MPU/PMP-executed code |
| Per-page fault cost | One exception + 4 KB load + cache maintenance + barrier; amortized over all instructions in the page |
| Dirty code/JIT writeback? | Not for read-only text; optional dirty-code flag + code swap slots can be added later |
| Existing ELF/ABI changes? | Linker/layout changes (target base, RX/rodata/data split, page-boundary packing) but **no per-instruction ABI changes**; function pointers remain ordinary addresses |

**Important consequence:** Level 1 is **demand loading / code caching**
within an executable arena, not a way to exceed the arena's address range.
If code is larger than the arena, Level 1 alone cannot hold all logical
code pages simultaneously at fixed addresses. It can still be useful:

- code larger than SRAM/stack pool but fitting a 512 KB–1 MB PSRAM code
  arena, loaded lazily to avoid slow startup/SD copy of unused pages;
- code pages kept compressed in a backing store and decompressed into the
  arena on demand (only one page's expanded memory required at a time, but
  total expanded code still must have unique fixed addresses in arena);
- code in Flash XIP for most functions and a subset in the PSRAM arena?
  Mixing requires relocating a subset to different addresses; existing
  non-PIC code cannot have one function at Flash address and another copy
  at PSRAM address unless linked for those chosen addresses (SCL can link
  for chosen bases, but one app's symbols have one address; two copies are
  two relocations/versions). Keep the boundary simple: an app is either
  Flash-XIP or paged-arena, not split arbitrarily per page.

### 3.1.3 Concrete integration with the existing Waveshare memory map

Current ARM PSRAM layout (nominal) uses all 8 MB:

| Range | Current ARM | Current RISC-V |
|---|---:|---:|
| L2 page tables | 0–512 KB | 0–512 KB |
| App area | 512 KB–1 MB | 512 KB–1 MB |
| Library windows | 1–1.5 MB | 1–1.5 MB |
| PSRAM heap | 1.5–2.5 MB | 0 (kept as swap) |
| PSRAM fast swap | 2.5–8 MB nominal | 1.5–8 MB nominal |
| Top swap bitmap | last 32 KiB of PSRAM | last 32 KiB of PSRAM |

To create a code arena, **carve it from PSRAM and remove the overlapping
physical bytes from the data swap tier** (the cached and uncached PSRAM
aliases are the same chip, so a code arena and swap backend must be
disjoint physical offsets). Example proposals, configurable as
`code_arena_kb`:

- **MVP 512 KB arena** (128 × 4 KB pages):
  - ARM: PSRAM `0x11280000`–`0x112FFFFF` (cached alias; executable);
    swap tier begins at `0x11300000` (cached) / `0x15300000` (uncached),
    leaving 5.0 MiB nominal before bitmap (1,272 usable 4 KB slots after
    the 32 KiB bitmap, instead of 1,400);
  - RISC-V: PSRAM `0x11180000`–`0x111FFFFF` (cached alias); swap tier
    begins at `0x11200000` / `0x15200000`, leaving 6.0 MiB nominal
    (1,528 usable slots instead of 1,656);
- **1 MB arena** (256 pages):
  - ARM `0x11280000`–`0x1137FFFF`, swap begins `0x11380000`, 4.5 MiB
    nominal (1,144 usable slots);
  - RISC-V `0x11180000`–`0x1127FFFF`, swap begins `0x11280000`, 5.5 MiB
    nominal (1,400 usable slots).

The arena address is in the **cached PSRAM alias** for instruction fetch
and, in the MVP, for code-manager writes as well. Writing through the
cached alias matches the upstream `psram-exec` recipe: a 4 KB copy from
an SRAM staging buffer into cached PSRAM, then clean-by-address (`op 3`)
followed by invalidate-by-address (`op 2`) for every 8-byte line,
followed by `dsb sy; isb` (ARM) or `fence iorw, iorw; fence.i`
(RISC-V). The clean pushes the CPU's cached stores into PSRAM; the
invalidate drops any stale fetch line so the retried instruction refetch
comes from the new bytes. Verify the 4 KB copy before marking the page
resident; the upstream test retries a failed copy and checks it back.

The **uncached alias** (`cached address + 0x04000000`) is useful for DMA
or if the cached arena is made read/execute-only in the MPU/PMP. If the
manager writes through the uncached alias, it must **not** blindly run
clean-then-invalidate on stale cached lines afterwards: cleaning an old
dirty cached line could write stale bytes over the new page. The safe
uncached-write sequence is to ensure the cached range has no dirty CPU
lines, write via the uncached alias, then **invalidate** the cached
alias lines (not clean them), execute barriers, and retest. Treat
uncached-alias writes and read/execute-only protection as a later
hardening step; start with cached-alias writes, which are already proven.
Because both aliases reach the same physical PSRAM, an MPU/PMP
read/execute-only region on the cached alias plus a writable, non-execute
uncached alias also requires careful MPU/PMP priority placement so it
does not mask the VRAM trap, and current apps are privileged anyway, so
it is hygiene/integrity rather than a security boundary.

**Staging is mandatory for Flash sources.** Do not copy bytes directly
between the QSPI Flash XIP window and the PSRAM cached/uncached window:
the upstream `psram-exec` notes found that interleaving the two QMI
windows is unreliable, and they stage Flash → SRAM buffer → PSRAM with
verify/retry. The code manager should therefore own a resident 4 KB SRAM
staging buffer (or reuse an existing stream buffer under the code-manager
lock) for page-ins from Flash, PSRAM or SD before writing the arena. The
same staging buffer works for SD reads: the SPI/SD driver fills SRAM,
then the manager copies SRAM → cached PSRAM.

Config/port changes (implemented in this branch; current `os_config.json` sets `code_arena_kb = 512`, `0` disables the arena/runtime):

- `os_config.json` / `cmake/os-config.cmake`: `code_arena_kb` (multiple
  of 4; 0 disables, current value `512`), validated so that `lib_area_kb + psram_heap_kb +
  code_arena_kb + CODE_ARENA_META_KB <= 4096` (at least 3 MB of PSRAM swap
  remains from the 1 MB PSRAM start of the lib/heap area). Derived
  defines: `CODE_ARENA_BASE`, `CODE_ARENA_PAGES`, `CODE_ARENA_META_KB`,
  `CODE_ARENA_STAGING_BASE` and `CODE_ARENA_DESC_BASE`. The PSRAM swap
  offset (`TLB_PSRAM_SWAP_OFF`) includes the arena and metadata, and
  `PSRAM_SWAP_MB_STR` is generated from it (no longer restricted to the
  old 1.5 / 2.5 MB cases in `main.cpp`). `main.cpp`'s static assertion now
  includes `CODE_ARENA_KB + CODE_ARENA_META_KB`.
- `tlb_smmu/src/ports/rp2350_uos_smp.cpp` and `_rv.cpp`: already use
  `kPsramSwapOff = TLB_PSRAM_SWAP_OFF` and `kPsramSwapBytes = 8 MB -
  kPsramSwapOff`, so the swap backend, bitmap and QMI are automatically
  disjoint from the arena; no extra subtraction is needed.
- Metadata: one 12-byte `code_page_t` per arena page, reserved as 16
  bytes/page, plus a 4 KB PSRAM staging slot, in a 4 KB-rounded PSRAM
  metadata block at `CODE_ARENA_DESC_BASE`, immediately after
  `CODE_ARENA_BASE` and before the swap tier. Active page-in staging uses a
  dedicated 4 KB SRAM buffer (`s_code_stage`) instead; when
  `CODE_ARENA_PAGES > 0`, `kArenaBytes` is reduced by 4 KB (ARM 384 KB/96
  frames and RISC-V 340 KB/85 frames at the current 512 KB arena; with
  `code_arena_kb = 0` it stays 388 KB/97 and 344 KB/86). The reserved
  PSRAM staging slot is kept for now so the derived layout/config stays
  compatible.

### 3.1.3.1 Dynamic app admission: do not make `max_procs = 6` the design

**Implemented on this branch (slice 5).** The starting Waveshare UnixMixt
tree had `max_procs = 6` in `os_config.json`; `max_procs` is now an
optional compatibility cap (default `0`: no cap) and admission is decided
at run time up to the explicit trap-safe upper bound `MAX_PROC_SLOTS = 16`.
Process descriptors are allocated from the SRAM pool on admission and freed
on reap (the pointer table itself is tiny); library data windows are a
runtime bitmap over `lib_area_kb / lib_window_kb` (8 × 64 KB by default),
taken only when an app actually uses `.lib` files and freed at exit; guest
mailbox task IDs are allocated independently of the process-slot index;
thread binds are sized from `MAX_PROC_SLOTS` (64) and checked on bind;
`DL_EXIDX_MAX = 64`. `exec` reports a clear error and releases every partial
allocation when a descriptor, SRAM block, library window, guest task,
thread bind or code-arena span is unavailable. The historical analysis
below explains why the old fixed cap was removed. The code arena is a shared pool of pages; it is not divided
one-sixth per process. If the OS admits more apps, the same 512 KB / 1 MB
arena is simply shared by more live code spans, and each app gets fewer
pages; if only one or two large apps run, they can use almost the whole
arena. The constraint is always

```text
sum over live paged apps of ceil(RX_text_bytes / 4 KB) ≤ arena pages
```

**Why 6 existed in the starting tree.** `max_procs` was a compile-time
configuration in `os_config.json` that sized several static kernel
structures and fixed resources:

- `s_procs[max_procs]` (~912 B/slot ARM, ~864 B/slot RISC-V) and other
  per-process arrays (`s_pool_v`, `s_pheap_v`, `DL_EXIDX_MAX =
  4 × max_procs`);
- per-slot library data windows: 64 KB PSRAM each at
  `0x11100000 + slot × 64 KB` (`lib_area_kb` currently holds six inside
  512 KB; eight × 64 KB also fits 512 KB);
- guest mailbox task slots: `72 + 80 B` per task in the 1 KB mailbox, at
  most **11** guest tasks (then tied to `guest_max_tasks ≥ max_procs`;
  now task IDs are allocated dynamically and decoupled from process slots);
- TLB thread binds: now `MAX_PROC_SLOTS × (2 + uos_threads_per_proc) ≤ 64`
  (64, checked on bind; 24 at the old fixed six);
- eight mux terminal channels (apps beyond eight can run headless);
- the SRAM process pool: default apps reserve 16 KB stack + 8 KB heap,
  so 260 KB ARM / 216 KB RISC-V holds about 10 / 9 default apps before
  `max_procs` becomes the first limit;
- an independent `TLB_MAX_SPACES = 16` address-space limit.

Upstream documentation records that six is the default, eight processes
were built and tested on the ARM root, and the mailbox ceiling is 11 guest
tasks. RISC-V at eight is close to its µOS++ heap floor and needs board
validation. So removing the fixed 6 is a real refactor, not one config
edit: the process control blocks, TLB binds, library windows, pool block
tables and guest task mapping must become dynamically allocated (or be
decoupled from the process-slot index) with a safe compile-time upper
bound only where interrupt/trap-safe storage requires one.

> **In plain English — “let the OS decide” means runtime admission, not
> no limits.**
> A microcontroller has no infinite memory: stacks, heap, library windows,
> TLB address spaces, guest mailbox slots and code-arena pages are all
> finite. Instead of saying “at most six apps, forever,” the desired model
> is: when `exec`/`spawn` asks for a new app, the OS checks whether a
> process descriptor, TLB space, thread binds, library window, SRAM pool
> block, terminal (or headless), guest task (if a guest) and a contiguous
> code-arena span are all available. If they are, the app runs; if not,
> the call returns a clear busy/out-of-memory error. The limit becomes the
> resources actually free at that moment. Some kernel arrays still need a
> compile-time **upper bound** for safe trap/IRQ bookkeeping (for example
> `MAX_PROC_SLOTS` or the existing `TLB_MAX_SPACES = 16`), while the
> number of apps that can run is chosen dynamically by the allocator.

**Recommended architecture for the implementation.** Treat process
admission and code-arena admission as two cooperating resource checks at
`exec`:

1. **Code plane:** the code-arena allocator finds a contiguous free page
   span for the app's entire linked RX image (rounded to 4 KB plus
   boundary padding), marks it reserved/stubbed, and returns its fixed
   base. On app exit the span returns to the arena allocator. Pages are
   never statically assigned to a process slot, and the multi-app split
   is never hard-coded.
2. **OS resources:** the OS allocates a process descriptor from a
   preallocated bounded pool, a TLB address space, thread-bind entries,
   an SRAM/PSRAM pool block for stack/globals/heap, a free 64 KB library
   window if needed (store the chosen window ID in the process, rather
   than assuming `window = slot`), a terminal or headless flag, and — for
   a guest — a free mailbox task index (decoupled from the process index,
   so native apps are not capped at the 11-guests mailbox limit).
3. **Failure is clean:** if any allocation fails before the app starts,
   release the partial allocations and return an error; no app is killed
   and no fixed “max_procs = 6” rejection is needed. If all checks pass,
   the OS has decided to run the app.
4. **Keep an upper bound only as a safety bound:** size fixed trap/IRQ
   arrays (e.g. process-descriptor pool slots, thread binds, guest mailbox
   tasks) from an explicit maximum such as `MAX_PROC_SLOTS` or
   `TLB_MAX_SPACES`. Within that bound, occupancy is dynamic and
   allocator-driven. Raising the absolute bound later is a memory/layout
   decision, not a change to `exec` semantics.

The implementation keeps `MAX_PROC_SLOTS = 16` only as the explicit
upper bound for the trap-safe table/thread-bind arrays; within it, the
live count is allocator-driven. The self-test's `--all` run spawned 12
concurrent apps on both roots with the default `max_procs = 0` (12 × 20.5 KB
of case-app pool blocks + 12 descriptor blocks fit the 260/276 KB pools),
and the full 512 KB-arena arms also run the paged fixtures through the same
admission path. PSRAM/SD code backings beyond the Flash extent and a
unified elastic PSRAM manager remain future work; see §11.

### 3.1.4 Code page descriptor and state machine

```c
typedef enum {
  CODE_PAGE_FREE = 0,       /* unassigned */
  CODE_PAGE_STUBBED,        /* page has trap pattern, backing readable */
  CODE_PAGE_RESIDENT,       /* real code bytes present */
  CODE_PAGE_LOADING,        /* another core is filling it */
  CODE_PAGE_FAULTED         /* backing missing / validation failed */
} code_page_state_t;

typedef struct code_page {
  uint16_t owner_slot;      /* process slot / code space id, or 0 free */
  uint16_t logical_page;    /* page index within that app's code image */
  uint8_t  state;           /* code_page_state_t */
  uint8_t  flags;           /* dirty, pinned, active, clean, ... */
  uint16_t active_pins;     /* active call-stack/exception pinning if needed */
  uint32_t access_tick;     /* LRU / CLOCK age */
  uint32_t backing_ref;     /* flash extent offset, SD page LBA, or PSRAM slot */
  uint32_t crc;             /* optional per-page CRC32 for SD/archive integrity */
} code_page_t;
```

For **Level 1 identity mapping**, `page_index` is simply
`(pc - CODE_ARENA_BASE) >> 12`; there is no page-table walk and no
per-process remapping of a slot to a different logical page while the
process lives. The descriptor's owner is needed for accounting/teardown,
for cache invalidation/eviction coordination, and to know which backing
store page to load.

If a process exits, its arena slice is returned to the allocator; its
slots are filled with trap patterns and can be reassigned to a later
process. No live thread can be executing there after the process is
reaped.

### 3.1.5 Backing-store choices

The code backing store is clean/read-only (for normal compiled text), so
**eviction does not require writing a page back**. The design separates
three possible backing tiers; start with the first for the MVP:

| Backing | Source of page bytes | Page-in path | Capacity | Notes |
|---|---|---|---|---|
| **Flash app store extent** | Already linked page images in the 12 MB flash store (new `FK_CODEPAGE`/extended `FK_APP` layout or a dedicated code-image extent) | CPU copy Flash → 4 KB SRAM staging → cached PSRAM arena, under flash lock; no Flash erase | 12 MB total shared with XIP app cache | Best first step: existing flash streaming/CRC/directory machinery; no SD I/O in fault handler; code is already persistent and validated. Note: flash is XIP-readable while normal; XIP-off flash writes must not coincide with code fault; stage to avoid interleaving QMI windows |
| **PSRAM code cache / fast backing** | Page images copied into a PSRAM code-store area at `exec` | Copy from PSRAM backing → 4 KB SRAM staging → cached PSRAM arena, ~tens–hundreds µs per 4 KB | Remaining PSRAM after arena/data use; fast-swap capacity is the trade-off | Good for hot lazy loading; if total code > PSRAM capacity, this is just an L2 cache in front of SD |
| **SD code archive / app file** | A linked code-page archive on FAT32 (or a reserved raw partition/code file), page manifest + CRCs; page bytes read via SPI1 | CPU/SD multi-sector read; ~ms per 4 KB at Waveshare SPI1 41.66 MHz (~1.2 ms 4 KB read) | Up to SD size (1 GB+ raw or FAT file size) | Only way to execute code larger than Flash/PSRAM; fault handler needs a lock-safe raw/FAT sector path, no filesystem mutex deadlock; readahead/prefetch strongly recommended; keep code pages clean and CRC-check optional |

A **code page** in the store should be page-aligned and self-contained:
4 KB of final RX text bytes for a specific fixed arena address, optional
per-page CRC32, and a manifest (owner/app ID, code base, page count,
page-to-backing mapping). The manifest can be part of the app-store header
or a sibling code-archive header.

> **In plain English — why “swap” for code is mostly “clean paging”, not
> writeback.**
> In data swap, an evicted dirty page must be **written** to PSRAM/SD so
> its changed bytes are not lost; later it is read back. Normal program
> code is read-only and already exists in the app file/archive. If an
> evicted code page is needed again, the OS can simply **read the original
> bytes again**; there is nothing dirty to save, so eviction costs no SD
> write and no wear. Only generated/JIT code (or self-modifying code)
> would need a real dirty-page writeback through a code swap tier; a dirty
> bit and code-swap slots can be added later if JIT is implemented.

### 3.1.6 Fault handler algorithm (Level 1)

All trap/manager code must reside in SRAM or fixed Flash/SRAM and must not
depend on code-arena pages.

```text
on UsageFault/illegal-instruction exception:
  pc = faulting_pc (ARM stacked PC, RISC-V mepc)
  if pc is outside [CODE_ARENA_BASE, CODE_ARENA_BASE+CODE_ARENA_BYTES):
      dispatch to the normal app-fault handler (real UDF/illegal instruction)
  slot = (pc - CODE_ARENA_BASE) / 4096
  offset = pc & 0xFFF
  lock code manager lock (SIO spinlock chosen separately from TLB lock 31)
  desc = &code_pages[slot]
  if desc is not valid/owned:
      unlock; normal fault
  if desc.state == CODE_PAGE_RESIDENT:
      unlock; normal fault   /* a genuine UDF/illegal instruction in live code */
  if desc.state == CODE_PAGE_LOADING:
      /* another core is loading; wait (spin) or retry after lock */
      ...
  desc.state = CODE_PAGE_LOADING
  unlock?  /* or keep lock while copying; need a state check protocol */
  read 4096 bytes from desc.backing_ref into the resident 4 KB SRAM
      staging buffer (Flash or SD source; never read through VRAM and
      never execute from the staging buffer/code arena)
  copy staging buffer -> CODE_ARENA_BASE + slot*4096 through the cached
      PSRAM alias (direct physical address; do not trap the data SMMU)
  xip_cache_clean_invalidate(CODE_ARENA_BASE + slot*4096, 4096)
      /* op 3 clean then op 2 invalidate every 8-byte line, with barriers */
  ARM: dsb sy; isb          / RISC-V: fence iorw, iorw; fence.i
  (verify the 4 KB copy; on failure mark FAULTED and fail the app)
  lock; desc.state = CODE_PAGE_RESIDENT; desc.flags &= ~DIRTY;
  unlock code manager lock
  return from exception without changing PC  /* retry same instruction */
```

Important practical details:

- **Cache and instruction pipeline:** writing code into PSRAM does not
  update the CPU's fetch path automatically. After every page fill or
  eviction, clean (op 3) all lines covering the 4 KB page, barrier, then
  invalidate (op 2) all lines covering it, then instruction-sync barrier.
  For 4 KB with 8-byte lines that is 512 clean writes + 512 invalidate
  writes in the maintenance window at `0x18000000 + (addr - 0x10000000)`;
  the existing `xip_cache_clean_invalidate()` helper in
  `tests/rp2350-unix-lite/main.cpp` shows the address arithmetic, and the
  upstream `psram-exec` fixtures show the full `dmb/dsb/isb` or
  `fence/fence.i` sequence. Cleaning before invalidating is correct when
  the page was written through the cached alias; for an uncached-alias
  write use invalidation only (see §3.1.3). If the XIP cache is per-core
  or the other core may have prefetched the page, send an inter-core
  shootdown/park handshake and apply the same maintenance on both cores
  before either returns to code in that page.
- **Known-good recipe:** mirror the `psram-exec` loader (SRAM staging,
  cached-alias copy, clean+invalidate, verify/retry, barriers) instead of
  inventing a new PSRAM write path. Do not interleave the Flash XIP and
  PSRAM QMI windows in a tight copy loop.
- **Locking and interrupt state:** the fault handler must not take normal
  µOS++ mutexes (it may interrupt the scheduler). Use a dedicated hardware
  SIO spinlock (do not reuse spinlock 31 used by the data SMMU if the code
  path could nest with data page faults), with a fixed lock ordering. Keep
  interrupts masked on the faulting core while manipulating the page and
  cache; do not call FAT/OS functions that expect interrupts or mutexes.
- **Other core executing the victim:** for Level 1 each slot's logical
  page never changes, so filling a stubbed page cannot overwrite different
  code; but replacing a **resident** page with trap markers to reclaim its
  contents would be unsafe if another core is executing inside it. The
  simplest safe rule is: **the code manager itself never evicts a page
  unless no thread of that process can be executing there**. With identity
  slot-per-page and no pressure to reassign slot addresses, there is no
  need to evict resident pages at all in the MVP (code arena pages can be
  loaded lazily and remain resident until process exit). A CLOCK/LRU
  eviction feature can be added later with active-page pinning or a
  stop-the-world check of both cores' PC/stack (see §3.4).
- **Exceptions/AI faults in resident code:** if `desc.state == RESIDENT`
  and the fault came from a real `UDF`/illegal instruction in the app, the
  handler must not treat it as a code-page miss; it forwards to normal
  app-fault termination. Verify the instruction at PC is actually the
  trap marker (or simply check the page is stubbed/absent).
- **Writes to code pages:** in the MVP the fault handler writes through
  the cached alias from the SRAM staging buffer and runs clean+invalidate
  (the proven path). App code should not write RX pages; if an app writes
  to a resident code page it could corrupt running code. A later hardening
  step can mark the cached alias read/execute-only in MPU/PMP (where
  region/entry priority permits), write only through the uncached alias
  with invalidate-only maintenance, and provide a controlled
  `code_patch()` syscall for JIT/self-modifying code.
- **XIP-off flash writes:** never load code pages from PSRAM/SD/Flash while
  XIP is off; the flash writer runs from SRAM with interrupts off and
  parks Core 1. Keep all flash transaction code and its handlers resident;
  a code fault cannot occur in the writer path. If an app is executing
  from PSRAM code arena, ensure no other core is running it when a flash
  write happens (Core 1 is parked or guest halted; Core 0 runs only the
  resident writer), as with existing PSRAM fallback code rules.
- **Recursion:** the page-load path uses only direct memory/SD accesses
  and resident code; it must never fetch from the code arena or from the
  data-SMMU VRAM window.

### 3.1.7 How the loader builds page images (SCL integration)

Current SCL patch 0007 splits an `ET_REL` set into two arenas:
code (non-writable: `.text`, `.rodata`, `.ARM.exidx`) and data (writable:
`.data`, `.bss`, init/fini). For paged code, add a **three-way split**:

1. **RX text pages:** sections with `SHF_EXECINSTR` (`.text*`) → page
   images in the code arena/backing store. Each 4 KB page must contain
   whole instructions, with no instruction straddling a page boundary.
2. **R read-only data:** `.rodata`, strings, jump tables, `.ARM.exidx`,
   `.eh_frame`/`.ARM.extab` → stay in fixed non-evictable memory (e.g.
   Flash XIP extent or a fixed PSRAM `rodata` area), never overlaid by
   trap markers.
3. **RW data:** `.data`, `.bss`, `.init_array`, `.fini_array` → existing
   `Cache Data` PSRAM / fixed-VA VRAM / SRAM pool.

Loader steps for a Level-1 paged app:

1. Allocate a contiguous **code span** from the code arena (size = pages
   needed for app + linked ordinary libraries, rounded to 4 KB; if it
   does not fit, fall back to Flash XIP or report failure). Choose the
   span base; the app and its linked libraries are linked/relocated for
   that base (SCL already supports arbitrary code run addresses via
   `reloc::stream_options::code_run` / `area.run`; use a new stream sink).
2. Link only RX text into a **page-aware stream sink** that emits 4 KB
   page images with boundary padding; stream them to the backing store
   (flash extent / PSRAM code cache / SD code archive) and compute optional
   per-page CRC32. At the same time collect rodata/unwind/data via the
   existing split paths (rodata in fixed Flash/PSRAM, data in existing
   globals block).
3. Fill the arena pages with the trap pattern and mark descriptors
   `CODE_PAGE_STUBBED`; set the process entry/function pointers to the
   arena addresses. First fetch of each page triggers lazy load.
4. For an **already-cached** paged app, keep the backing page images and
   manifest in the normal flash app store/code cache; `exec` needs only
   the existing keys + code-base/arena span; no relinking if the span base
   is the same (or store per-base variants if dynamic spans are used).
   A conservative MVP can give a live app a stable fixed code span while
   it runs (possibly reusing the process slot's cached span) so its base
   never changes during execution, or rebuild/relink when a new span is
   assigned. The span is allocated dynamically from the shared arena;
   nothing requires a fixed six-way partition.

> **In plain English — why the loader needs three buckets instead of two.**
> Today SCL puts “code + constants + unwind tables” together in the code
> area because they are all read-only and Flash can hold them. In a
> replaceable code page, constants and unwind tables must never be
> overwritten with trap markers (a data read would not fault and would see
> garbage), and C++ unwinding must still find frame tables while a code
> page is absent. So separate **executable text** (replaceable/paged),
> **read-only constants/unwind data** (fixed), and **writable data**
> (existing paged data memory). This is the main loader change even for
> Level 1.

### 3.1.8 Page-boundary and literal-pool handling

The SCL code stream currently emits one contiguous code run for
`measure_split_set_no_init` / `load_split_set_stream_no_init`. A paged
code sink needs a layout pass:

- Decode the target ISA's instruction lengths (Thumb-2 / RVC) while
  assigning offsets, so if the next instruction would cross a 4 KB
  boundary, insert a 16-bit NOP (ARM) / 16-bit compressed NOP (RISC-V, if
  needed; 4-byte alignment already avoids 32-bit crossings) and adjust
  subsequent addresses/relocations. This is similar work to a linker
  relaxation/page-padding pass; it must run before relocation/value
  resolution because inserted padding shifts addresses.
- Keep literal pools with the code page that references them. On ARM GCC,
  literal pools are emitted in `.text` near function bodies; ensure each
  function/literal-pool group stays inside one page or move literal pools
  to fixed `.rodata` by changing compile/link flags/relocation policy. If
  a literal pool is in a page that can be trap-stubbed while a function in
  another resident page reads it, that data read would silently fail. Test
  with real C++/C apps and inspect `objdump` literal symbols (`.LC*`,
  `.LANCHOR*`).
- Preserve local entry offsets/page offsets correctly: the trap handler
  uses the **full PC**, including intra-page offset. If code execution
  branches into any byte/halfword offset of a page, the repeated trap
  pattern catches it at exactly that offset; after page load, the real
  instruction at that offset runs.
- Do not allow a code page to contain an inline data table read by a
  different page unless the table is in fixed `.rodata`; enforce this in
  the linker/layout checker.

### 3.1.9 ABI and toolchain impact

For **Level 1** with fixed slot-per-logical-page addresses, the app ABI
is almost unchanged:

- code addresses remain ordinary addresses (inside the arena span);
- function pointers, return addresses, vtables, jump tables remain
  ordinary addresses; no gates or shadow stacks are needed as long as
  each logical page keeps its own fixed slot address;
- relocations are resolved once at `exec` for the chosen code base; page
  reloads copy final bytes (no per-page relocation on fault);
- `.rodata`/unwind must be split out (loader/linker change);
- page-boundary padding/literal-pool layout is a linker/pager change;
- SCL needs a page-sink mode and manifest/metadata, and `main.cpp` needs
  a `UNIX_CODE_PAGED` or automatic selection path; fallback remains
  Flash XIP / one SRAM block (the MVP `UNIX_CODE_PAGED` path for a
  page-separated native fixture is implemented; see §11);
- the fault handler is added to the kernel (ARM UsageFault vector; RISC-V
  illegal-instruction/breakpoint case in the trap entry), but app source
  code is unchanged.

This makes Level 1 a realistic **prototype feature**: no per-instruction
interpreter, no call gates, and existing apps can be tested in paged mode
with a small linker/layout extension.

### 3.1.10 MVP footprint and rough cost

| Resource | 512 KB arena | 1 MB arena |
|---|---:|---:|
| Code pages (4 KB) | 128 | 256 |
| Descriptor memory (24 B each, SRAM) | ~3 KB | ~6 KB |
| PSRAM stolen from swap tier | 512 KiB | 1 MiB |
| ARM nominal fast swap remaining | 5.0 MiB (1,272 usable slots) | 4.5 MiB (1,144 usable slots) |
| RISC-V nominal fast swap remaining | 6.0 MiB (1,528 usable slots) | 5.5 MiB (1,400 usable slots) |
| Page-fault trap overhead | one exception ~ several µs | same |
| 4 KB page-in copy (PSRAM/Flash) | tens–low hundreds µs (measure) | same |
| 4 KB page-in copy (SD SPI1) | ~1.2 ms at 41.66 MHz + lock/FAT overhead (measure) | same |

The code manager’s own code and data (fault entry, cache maintenance, page
copy, bitmap/descriptors) should stay in SRAM or fixed Flash; it must not
live in the paged arena. A small **SRAM hot-code cache** (e.g. 8–16 KB)
could later accelerate the hottest code pages or hold code-manager
helpers, but the current SRAM budget is already tight (388/344 KB arena,
96 KB tables, 32 KB bitmap, 24 KB cache globals, process table, stacks;
only about 3 KB spare on ARM and ~54 KB µOS++ heap on RISC-V in the current
baseline), so do not assume free SRAM.

# 3.2 Level 2A — Explicit overlay slots (code larger than the arena)

When total RX code exceeds the arena, an identity page cache cannot
assign every logical page a unique fixed address. The simplest honest
extension is an **overlay manager**:

- reserve `N` fixed 4 KB (or larger) **overlay slots** at fixed addresses
  in the code arena; each slot contains trap markers when empty;
- split the app's cold code into explicit **overlay pages/segments**
  linked at the address of a slot (or one build per slot if needed);
- an overlay call (`overlay_load(slot, overlay_id)` / generated call
  veneer) checks whether the slot holds the requested overlay, evicts a
  non-pinned overlay if necessary, loads the requested page(s) from the
  backing store into the slot, flushes cache, then calls the overlay entry;
- **do not overwrite a slot that has an active call frame on the stack**:
  the overlay runtime tracks pin counts per slot (the application/compiler
  emits enter/leave marks around overlay calls) or restricts switching to
  explicit safe points where no active call into that slot exists;
- code in each overlay is linked for the **slot's fixed address**, so
  return addresses, relative branches and literal pools within an overlay
  stay valid while it is resident; cross-overlay calls go through the
  explicit loader API, not raw function pointers;
- `UNIX_APP_NEEDS`-like declaration or an app manifest lists overlays and
  their slot bindings; the loader writes overlay images to the backing
  store at `exec` (or takes them from flash app store extents).

This does not make arbitrary existing ELF apps transparently larger than
the arena, but it makes **huge cold code** possible with native speed and
no CPU emulation, using a manageable compiler/linker/runtime contract.
It is a good second phase if the target workload (e.g., a large set of
cold functions, codecs, tables of generated code) can be split along
function groups. The main costs are developer/compiler segmentation,
call-site/pin discipline, and no support for arbitrary function pointers
into unmapped overlays unless calls are routed through generated gates.

> **In plain English — overlays are like switching folders in the same
> desk drawer.**
> If the code is too big for the executable area, reserve a few “slots”
> at fixed addresses. A slot can hold different overlay modules at
> different times, but each module is compiled to run at that slot's
> address. Before calling an overlay, the program asks the OS to load it
> into the slot (from SD/PSRAM/Flash). As long as you never overwrite a
> slot that an earlier function still needs to return into, everything
> runs at normal speed. It is explicit work for the app/linker, not a
> transparent hardware page table.

# 3.3 Level 2B — Transparent relocatable code with a software code TLB (research)

To get **transparent** code larger than the arena (any function call or
return automatically pages code in/out at arbitrary slots), code must be
**position-independent or relocatable per slot**, and all cross-page
control transfers/function pointers must be mediated. This is the true
analogue of a data SMMU/TLB for code, and it is research-grade on this
hardware. A possible architecture:

```text
logical code space: page IDs 0..M-1, each page relocatable/PIC
                      │
             software code TLB / page table
                      │ maps logical page → physical slot 0..N-1
                      ▼
   N fixed executable slots in SRAM/PSRAM (with trap markers when absent)
                      │
   call gate/veneer: call target_page+offset
        ├─ target page resident?  → branch to slot+offset
        └─ missing → load into victim slot, relocate, flush cache,
                     pin target + caller pages, branch to slot+offset
```

Required pieces and why they are hard:

1. **Relocatable code units:** every code page must be linked/relocated
   for whichever slot it occupies (page-level relocation records applied
   on page-in, or fully PIC). Existing apps are non-PIC `ET_REL`; `PIC.md`
   shows ARM single-pic-base is possible but requires a GOT base register
   and ABI changes; RISC-V has no equivalent standard single-pic-base and
   prebuilt libc/libgcc are not PIC. A page-relocation loader could apply
   page-local relocations to a slot base, but all cross-page symbols must
   be indirected.
2. **Call gates/PLT for every cross-page call and function pointer:** a
   direct call's target must not be a physical slot that can move; it
   must be a fixed gate address or a logical code ID resolved by the
   manager. Function pointers, C++ vtables, callbacks, constructors,
   `atexit`, unwind tables and libunix API entries all need the same
   representation. This is an ABI redesign.
3. **Active-page pinning/returns:** a return address points into the
   caller's slot; the caller page must not be evicted while any function
   on it is on the stack. Every function entry/exit (or at least every
   cross-page call/return) must maintain pin counts via compiler
   instrumentation or shadow stack. Interrupts/exceptions capturing a
   PC in a slot must keep that page pinned until the handler returns;
   longjmp/abort/exception unwinding must release pins correctly.
4. **Interrupts, exceptions and guests:** saved PCs are physical slot
   addresses; code can be evicted only with pin/active tracking on both
   cores. Guest apps under `rv_sup`/`arm_sup` add mailbox RPC round trips
   for page faults and per-ISA trap handlers.
5. **Self-modifying/JIT code:** needs dirty bits, writeback to code swap
   slots, and cache shootdown across cores; read-only apps avoid this.
6. **Toolchain work:** likely a custom compiler instrumentation pass
   (`-finstrument-functions` or a plugin) and linker/loader changes;
   existing prebuilt newlib/libm/libgcc and C++ exception metadata are
   obstacles (`PIC.md` §4 and §7).

Level 2B is the only way to have **transparent arbitrary native code
virtual addresses with swap** on this hardware without a full emulator.
It is a substantial research project, not a small extension of
`libtlb_smmu`; only pursue it for an opt-in new ABI, not for existing
`.elf` files.

# 3.4 Level 3 — Bytecode / JIT code over the existing data SMMU

If the requirement is “code pages that behave exactly like data pages
under the existing TLB/SMMU/PSRAM/SD swap, with truly arbitrary virtual
addresses”, the cleanest architectural solution is to **not make native
machine code the swapped representation**. Instead:

- compile apps/libraries to a compact **bytecode/IR** (a custom VM,
  WebAssembly-like, or a limited register VM);
- store bytecode pages as **ordinary read-only file-backed/VRAM pages** in
  the existing 256 MB data SMMU window — e.g. `mmap` file/backing pages or
  a global code-data VMA. The existing data TLB (`tlb_core.c`),
  two-level page tables, 32-entry Soft-TLB, SRAM arena frames, PSRAM fast
  swap and SD cold swap already page, evict and swap those bytecode pages
  automatically, with ASID isolation and CoW if needed;
- a resident **VM interpreter** in SRAM/Flash fetches bytecode through
  the data SMMU mapping (or bulk `tlb_read`/prefetch pages into SRAM
  frames) and executes it; bytecode operand stack, VM registers and
  program counter live in SRAM frames/ordinary memory; code never executes
  from VRAM directly (interpreter reads bytes as data);
- optionally, a **JIT** translates hot bytecode pages/basic blocks into
  native code in a Level-1 executable code arena; JIT pages are writable
  in the manager path, marked dirty, and can be written back to a code
  swap area when evicted (or regenerated from bytecode); cache
  clean/invalidate and code-page trap stubs apply as in Level 1;
- code size is bounded only by VRAM + PSRAM swap + SD swap; the 32 KB
  swap bitmap and tiered backend can include bytecode pages naturally,
  or use a separate quota/bitmap if code and data swap must be isolated;
- cost: interpreter dispatch overhead is large (commonly 10–100× slower
  than native code for integer/FP work; a JIT can recover hot paths but
  needs a translator and writable/executable cache coherent management);
  existing native C/C++ apps would need a compiler backend targeting the
  VM; prebuilt libraries/newlib would remain native and need gated access
  or a different runtime.

This is the **semantically pure “SMMU for code”** on this hardware: code
pages are ordinary virtual-memory pages under the existing data SMMU,
and the CPU is not executing them directly. It trades native performance
and toolchain compatibility for arbitrary code virtual memory + swap.
The existing data SMMU code already proves the virtual-memory half; the
new work is the VM/bytecode toolchain and interpreter (and optionally
JIT).

> **In plain English — why a bytecode VM gets code swap “for free”.**
> If program code is stored as bytes interpreted by a resident program,
> then those bytes are just data to the CPU. They can live at
> `0x60000000` in a virtual page, be evicted to PSRAM/SD, and be reloaded
> by the existing data SMMU exactly like a large array. The CPU never
> fetches its next instruction from those pages; it fetches the
> interpreter from SRAM/Flash and the interpreter reads the bytes. You
> get a true code virtual memory with swap, but you pay an interpreter
> (or JIT) cost and need a compiler that emits that bytecode.

# 3.5 Level 4 — Full instruction-fetch emulation (why not)

Theoretically one could mark the whole code area XN/no-X and handle
**every instruction fetch** by decoding and emulating each instruction in
C: the fault handler reads the instruction bytes from a virtual code page
(the data SMMU can page/swap them), updates emulated registers/flags/PC,
and returns to the next PC. The RP2350 trap hardware does provide the
faulting PC; `tlb_emulate.c`/`tlb_emulate_rv.c` already decode memory
instructions for data emulation. However:

- it needs a full Thumb-2 + FPU + exclusive/atomic + exception-return
  emulator (ARM) and RV32IMAC + A/CSR/atomic emulator (RISC-V); the
  existing decoders cover only load/store/AMO instructions;
- every instruction pays exception entry + decode + emulation (tens of
  µs to hundreds of µs), making C/C++ impractical; interrupts/exceptions,
  `svc`, `bx`, `pop {pc}`, IT blocks, VFP, unaligned, etc. are complex;
- C++ exceptions, guest supervisors and OS kernel calls assume real
  register state and native stack frames; emulating them in a fault
  handler is enormous and fragile;
- it would still not use the hardware's native execution and would make
  the existing Soft-TLB/interrupt architecture compete with a second
  interpreter.

It is useful only as a tiny teaching/debug stub or for a deliberately
tiny VM instruction subset; it is rejected as a general-purpose design.

# 4. How this fits with the existing TLB, SMMU, swap and VRAM

## 4.1 Keep data and code planes separate

- **Data VRAM/SMMU:** unchanged 256 MB virtual window, MPU/PMP data trap,
  Soft-TLB, L2/L1/VMA tables in PSRAM, SRAM frames, tiered PSRAM/SD data
  swap, fixed-VA shared-library data, named SHM. Do not put executable
  code in `0x60000000`–`0x6FFFFFFF`.
- **Code plane:** a different mechanism because the CPU fetches code from
  physical executable memory:
  - code arena in cached PSRAM/SRAM (executable);
  - code page descriptors + trap patterns + cache maintenance;
  - code backing store in flash app store / PSRAM code cache / SD code
    archive;
  - optional dirty/JIT code swap slots if generated code is supported.
- **Shared concepts, separate state:** you can reuse:
  - process/ASID lifecycle and process-table ownership;
  - hardware spinlocks (choose a different spinlock from data TLB's 31
    unless nesting is proven safe), cache maintenance helpers, SD lock
    ordering, guest mailbox mechanism;
  - metrics/`free`/diagnostics style (`code pages resident/stubbed/evicted`,
    faults, reloads, CRC errors, arena free bytes);
  - app-store directory/CRC/atomic commit machinery for backing images.
  Do **not** reuse the data SMMU PTE/LRU/TLB arrays directly as code
  page descriptors without separating semantics: data PTE maps a virtual
  address to a physical frame in software; code descriptor describes a
  fixed physical page's backing source and state. Mixing them risks
  corrupting data page tables and is unnecessary.

## 4.2 Using the existing SMMU swap backend for code bytes

There are two ways to reuse the tiered PSRAM/SD swap backend for code
pages, depending on the design level:

| Approach | How it works | Pros | Cons |
|---|---|---|---|
| **Separate clean code store** (recommended Level 1/2) | Code pages are final bytes stored in Flash extents / PSRAM code cache / SD code archive; page-in reads directly from that store; no data swap slots or data bitmap entries used for clean code | Simple semantics; no SD wear on eviction; code pages are immutable/CRC-checkable; fault handler reads direct backend (not nested data SMMU) | Uses separate code backing storage/metadata; code capacity tied to that store |
| **Unified slot/bitmap for dirty code** | Reuse `tlb_backend_t` tiered backend and `g_swap_bitmap` (or a dedicated code bitmap) for evicted dirty/JIT code pages; write 4 KB page via PSRAM/SD swap slots | One storage/swap manager; JIT pages can writeback/readback like data; uses existing PSRAM/DMA/SD code paths | Need to partition/limit data vs code slots; code clean pages should not consume slots; dirty code only; extra quota/eviction policy; fault handler locks with data SMMU |
| **VRAM-mapped backing** (Level 3/JIT source) | Store bytecode or cold code archive pages as file-backed/VRAM pages in the existing data SMMU; interpreter/code manager reads through SMMU virtual pages (or pre-faults them) | Reuses full data SMMU/LRU/POSIX VM and swap; code can be huge and demand-paged by existing TLB | Extra data page fault/nested paging on code page-in; interpreter code cannot execute from VRAM; bulk-read/prefetch needed; fault handler must not recursively fault while holding code lock without a defined order |

A clean, low-risk **code manager API** can abstract all three:

```c
typedef enum { CODE_SRC_FLASH, CODE_SRC_PSRAM, CODE_SRC_SD, CODE_SRC_VRAM } code_src_t;
struct code_backing_ops {
  int (*read_page)(uint32_t backing_id, uint32_t page_index, void* dst_4k);
  int (*write_page)(uint32_t backing_id, uint32_t page_index, const void* src_4k); /* JIT only */
};
```

The backing source is recorded per code page; only dirty/JIT pages need
`write_page` into PSRAM/SD swap. Clean code pages are reloaded from
immutable backing and eviction is free of writes/CRC updates.

## 4.3 Interaction with Flash XIP, Flash writer and XIP-off windows

- Cached app code in the Flash app store runs XIP and is **not paged**;
  it remains the default for normal apps (12 MB, no PSRAM carve-out, no
  code-fault overhead). The paged arena is an additional placement option
  (opt-in flag or selection rule) for code that needs it.
- Flash writes (`cache_build`, `flash put`, directory commit) run with
  **XIP off and PSRAM inaccessible**, Core 1 parked, Core 0 interrupts
  off, and writer code in SRAM. During that interval:
  - no code arena page fetch is possible;
  - the writer path and any code it calls must be in SRAM/ROM (existing
    rule);
  - paged apps must not be running on the other core (Core 1 parked/guest
    halted; Core 0 is in the writer path, not in app code). Do not call
    flash-write APIs from a paged-app code page or handle a code fault
    while XIP is off.
- If a paged app's code backing is in Flash app store, a Flash write to
  another extent cannot concurrently be read; the flash store already
  serializes with `flash_txn`/lock and Code1 park. The code manager should
  share the flash/store lock or copy backing pages into PSRAM code store
  before starting heavy paging if flash writes are expected.
- PSRAM code arena shares the 16 KB XIP cache with Flash XIP, page tables,
  and PSRAM data. Large code working sets will evict data/code lines; this
  is the same cache pressure as existing PSRAM fallback code. The code
  arena must not overlap the PSRAM swap physical range or the PSRAM top
  swap bitmap; all existing PSRAM consumers must be re-derived from the
  selected configuration.

## 4.4 Guest apps and dual roots

- **Native apps:** code-fault exception runs on the executing core
  (Core 0 or Core 1) directly in the root ISA; install the UsageFault
  (ARM) or illegal-instruction/breakpoint (RISC-V) handler on both cores
  just like the MPU/PMP trap handler.
- **Guests:** a guest code page fault is taken by the guest supervisor on
  Core 1 (`rv_sup` for RISC-V guest on ARM root; `arm_sup` for ARM guest
  on RISC-V root). The supervisor must:
  1. recognize the trap opcode/PC in the guest code arena;
  2. forward a request through the mailbox to Core 0's `guest-proxy`
     (code page ID, offset, backing ref);
  3. Core 0 loads the page into the physical code slot (shared SRAM/PSRAM),
     flushes/invalidates cache for both cores as required, and returns;
  4. the supervisor returns to the guest with the same PC so the retried
     fetch executes real code.
  This adds one mailbox round trip + page load per guest code-page fault;
  code-page misses should be rare enough that this is acceptable. The
  supervisor's own code and trap vectors must remain resident (SRAM/Flash)
  and must never be paged; guest pages/rodata/unwind handling must obey
  the same separation rules.
- **ARM root vs RISC-V root:** code arena bases/addresses may differ by
  root layout; app ELF relocations are already resolved per root by SCL,
  so a paged app can be linked for the root's code base. Cache
  maintenance and trap opcodes must be implemented separately for each
  ISA; test both native and guest paths.

## 4.5 Multi-core, context switch and shootdown

- Each core has its own exception entry; the code page table/manager lock
  is shared in SRAM. A page fill on one core must be visible to the other
  core's fetch path: clean/invalidate the XIP cache lines by address and
  execute synchronization; if caches are per-core, send an IPI/park to the
  other core and invalidate there too before it may execute that page.
- **Context switches** are safe with identity fixed slots: each process's
  code span is separate; a thread switch does not need code TLB flushing
  because there is no ASID-tagged code translation; the PC still points
  to the same slot/page.
- **Eviction/replacement** of a resident page needs a rule that the other
  core is not executing in that page. For the Level-1 MVP with fixed
  slot-per-page and no reuse for different logical pages, you can simply
  **never evict resident code pages until process exit** (lazy loading
  only; no page-out) or evict only at safe points. If page-out is desired
  to measure/cache behavior, implement:
  - pin currently executing pages per core (observe via an IPI/park or
    instrumented entries), or
  - stop the other core briefly for page replacement (similar to existing
    flash-write park), check its saved PC/stack, and choose a victim not
    in active use;
  - never overwrite a trap-stubbed page in a way that races with another
    core loading the same page; use state `LOADING` + spin/wait.
- **Data SMMU lock ordering:** code fault handler may call memory-copy or
  SD functions; define a strict order (e.g., code_lock -> SD port lock;
  never hold code_lock while calling a data VRAM access that could take
  TLB lock; avoid page backing in VRAM initially). Reuse the existing
  `tlb_port_lock`/SIO lock strategy carefully.

# 5. Safety, protection and correctness details

## 5.1 Protecting code pages from accidental writes

- CPU writes to the code arena through cached alias could corrupt code.
  Ideally mark cached PSRAM code-arena region **read/execute-only** in the
  MPU (ARM) and PMP (RISC-V), while the kernel writes pages through the
  **uncached alias** (different physical address window) with write access
  and non-execute. Then:
  - app/buggy code cannot overwrite executable code;
  - code manager writes via uncached alias, then **invalidates** (does not
    clean) the cached alias lines, executes barriers, and verifies; see
    §3.1.3 for why cleaning stale cached lines after an uncached write is
    dangerous. The MVP's cached-alias write + clean+invalidate remains the
    proven default until this protection path is tested;
  - on ARM, MPU regions are priority-ordered and `MPU_TYPE.DREGION` reports
    the count; the port already uses two regions for the data trap window
    (`mpu_region=0,1`), so add code-region entries carefully and check
    region count/priority at boot. The guest ARM supervisor
    (`tests/rp2350-unix-mixt/arm_sup/arm_sup.c`) installs its own MPU trap
    window and must mirror the code-region setup for guests;
  - on RISC-V Hazard3, PMP entries are priority-ordered and the current
    `tlb_pmp_rv.c` uses **locked entry 0 = VRAM trap**, **locked entry 1 =
    allow-all RWX**. Any higher-numbered PMP entry is masked by entry 1.
    To enforce code ROX/no-write permissions, you must restructure PMP
    entries (put specific code/uncached regions before an allow-all last
    entry, or leave the current permissive model). The RISC-V guest
    supervisor (`tests/rp2350-unix-lite/rv_sup/rv_entry.S`) programs the
    same two locked entries and must stay in sync. Until then, apps are
    privileged/trusted; protect code pages as an integrity convention, not
    a security sandbox.
- Keep **code manager state and trap handlers in non-writable or
  non-paged resident memory**; verify no app-writable pointer can reach
  metadata if untrusted apps are ever supported (they currently are not:
  apps run privileged and can access SRAM/PSRAM directly, as documented in
  `scl-tlb-smmu-synt.md`).

## 5.2 Integrity checking

- Optional per-page CRC32/hash in code metadata/header, verified on
  page-in from SD/PSRAM/flash. The existing flash store and SCL already
  use CRC32 for app/library files; reuse the same helper. CRC checking
  costs a few hundred CPU cycles per 4 KB page (negligible vs SD I/O,
  measurable vs PSRAM copy) and protects against partly written/corrupted
  archive pages. For a read-only code cache, a CRC failure marks the page
  `CODE_PAGE_FAULTED` and terminates/refuses the app rather than executing
  bad bytes.

## 5.3 Self-modifying code and JIT

- Normal app code is immutable; JIT/self-modifying code is not supported
  by the Level-1 clean-page model unless explicitly added:
  - write-protect RX code; expose a kernel API `code_patch(page, offset,
    bytes)` or JIT allocator that writes through the manager path,
    invalidates or clean+invalidates the cache as appropriate, and marks
    `CODE_PAGE_DIRTY`;
  - on eviction, dirty pages must be written to a **code swap slot**
    (PSRAM/SD) or regenerated from a higher-level representation; use a
    dedicated code swap area or reserved tiered-backend quota so code
    pages do not silently consume/overwrite data swap entries;
  - dirty-code integrity/versioning and cache shootdown across both cores
    are mandatory;
  - C/C++ JIT runtime code must respect instruction cache maintenance and
    calling conventions on both ISAs.
  Level 3 bytecode/JIT naturally requires this; for Level 1 read-only
  compiled code, skip it.

## 5.4 Code fault vs real app fault

The trap handler must distinguish:

1. **PC inside a code-arena page with state STUBBED/LOADING** and the
   instruction at PC is a trap marker ⇒ code page-in path.
2. **PC inside a resident code page**, or outside arena, with illegal
   instruction/undefined fault ⇒ normal app fault (`app_fatal`/SIGILL-like
   termination); never loop retrying the same instruction.
3. **Fault during kernel/code-manager path** (e.g., XIP off or data
   source invalid) ⇒ panic/diagnostic, not recursive page-in.
4. **Instruction access fault from MPU/PMP** (if a region accidentally
   disabled) ⇒ report with PC/fault status, don't confuse with trap stub.
   Keep trap-stub detection based on PC + descriptor state + instruction
   bytes or a small marker check; simpler is descriptor state:
   `STUBBED`/`LOADING` means expected page-in; `RESIDENT` means app fault.

## 5.5 rodata, literal pools, unwind and C++ runtime

- **`.rodata`:** fixed non-evictable memory (Flash XIP extent or fixed
  PSRAM rodata region); never trap-stubbed.
- **ARM literal pools:** embedded in `.text`; keep literal pool with its
  referencing code page or move to fixed `.rodata`; verify with
  `objdump -d` and tests. If a pool is moved, all literal-pointer
  relocations must target fixed rodata; SCL linker script/Makefile flags
  may need changes.
- **Unwind tables (`.ARM.exidx`, `.eh_frame`/`.extab`):** fixed rodata,
  never paged; exception throw/unwind must work while code pages are
  resident/stubbed. Return addresses into evicted code page are fine in
  identity model: when execution returns/continues, the page fetch traps
  and reloads same page.
- **C++ globals/vtables:** data/vtables in normal data/rodata (fixed);
  function pointers inside vtables point to code arena addresses, which
  are fixed per logical page in Level 1.
- **libunix/libgcc/newlib:** system dependencies that must stay resident
  (or be in Flash XIP fixed code); do not page runtime code needed inside
  the fault handler, interrupts, or exception entry. A paged app itself
  can call fixed Flash/SRAM runtime services; keep code-manager hooks in
  resident code.

# 6. Performance model and measurement plan

## 6.1 Expected costs

| Event | Expected order | Notes |
|---|---:|---|
| Normal resident instruction fetch | CPU speed (cache misses shared XIP cache) | Same as existing PSRAM cached code |
| Code trap (trap opcode + exception entry) | single-digit µs class (measure both ISAs) | Like a usage/illegal-instruction exception, not a data load/store emulation |
| Page-in from PSRAM/flash backing | tens–hundreds of µs for 4 KB | memcpy/DMA + cache clean/invalidate 512 lines + barriers; measure; DMA may beat CPU for 4 KB if cache coherence handled |
| Page-in from SD SPI1 41.66 MHz | ~1.2 ms read per 4 KB plus FS/lock overhead | Much slower; use prefetch/readahead and keep working set in PSRAM; avoid code thrash |
| Page eviction (clean) | low: write trap pattern + cache invalidate | No SD/PSRAM writeback if backing immutable |
| Entry/gate/pinning overhead (Level 2B) | per cross-page call/function entry-exit; measure | Avoid unless transparent paging needed |
| JIT/dirty page writeback | 4 KB copy to code swap, ~PSRAM/SD swap costs | Only for generated code |

The large unknowns to measure in Phase 0 are **exception entry/return
latency on both ISAs**, **4 KB clean+invalidate cost**, **two-core
coherence/shootdown for PSRAM code changes**, **whether chosen trap
encodings deliver expected faults from PSRAM** (especially RISC-V
debug/breakpoint behavior), and the **fault-handler cost with staging,
SD locking and retry**. Upstream `psram-exec` already proves cached PSRAM
is executable and that the clean+invalidate recipe works on ARM RP2350
and Hazard3 boards; the Waveshare PiZero OS integration still has to be
measured. The existing upstream measurements (Soft-TLB hit ~2.12 µs,
page walk ~4 µs, PSRAM DMA 71/89 µs, SD SPI1 ~1.16 ms read) provide
orders of magnitude for the fault/page-in budget.

## 6.2 Simple experiments before committing to implementation

1. **PSRAM exec + cache maintenance test (Waveshare OS context):** build
   on the upstream `psram-exec` recipe — copy a tiny Thumb/RV function
   from a resident SRAM staging buffer into a PSRAM cached-alias page containing
   trap markers, clean+invalidate the 4 KB range, execute it on both
   cores; repeat with different offsets and two cores concurrently;
   verify no stale instruction is fetched. Also test writing via the
   uncached alias with invalidate-only maintenance.
2. **Trap pattern test:** fill a PSRAM/SRAM page with `0xDExx` (ARM) or
   `0x0000`/`0x9002` (RISC-V), jump to offsets 0, 2, 4, ..., `0xFFE`;
   record fault PC and exception cause; verify handler can return to same
   PC after replacing the page. Test on Core 0 and Core 1 and as guest
   (through supervisor).
3. **Page-boundary hazard test:** deliberately put a 32-bit Thumb
   instruction starting at `0xFFE`; verify the packer prevents it and
   observe what happens if not. Test literal/rodata access from a
   trap-stubbed page to confirm the danger and enforce separation.
4. **MMU/PMP/MPU protection test:** mark PSRAM code arena RO+X via MPU/PMP
   and write via uncached alias from kernel; verify **invalidate-only**
   maintenance (not clean-then-invalidate) and no write traps on execute.
   Check `MPU_TYPE.DREGION` and region priority; experiment with PMP
   priority layout on Hazard3 (do not break existing VRAM trap), including
   `rv_sup`/`arm_sup` guest trap windows.
5. **Latency/copy microbenchmarks:** 4 KB page-fill from cached/uncached
   PSRAM, Flash XIP (staged via SRAM), and SD/FAT; cache clean/invalidate
   cost; trap round-trip; two-core contention.
6. **Flash XIP-off test:** confirm code arena/manager never runs during
   `flash_txn`, and no code fault can occur on Core 1 while parked.

# 7. Phased implementation plan

## Phase 0 — Hardware feasibility probes (Waveshare, no OS integration)
- Standalone test app/firmware on the Waveshare board (reusing the
  upstream `psram-exec` load/cache-maintenance recipe):
  - confirm cached-PSRAM execution on Waveshare with the standard
    clean+invalidate sequence (already proved on upstream ARM/Hazard3
    RP2350 boards);
  - verify trap patterns and exception entry/return on ARM and RISC-V,
    both cores and both guest supervisors;
  - measure trap/copy/cache-maintenance/staging costs;
  - verify MPU/PMP behavior, region/entry priority and protection options,
    including read/execute-only protection interactions with existing
    VRAM trap windows.
- **Exit gate:** all assumptions in §6.2 confirmed with measured numbers;
  stop/redesign if trap patterns, cache coherence or protection behavior
  do not behave.

## Phase 1 — Level-1 code page cache MVP (single-root native app first)
- Add `code_arena_kb` config + PSRAM layout carve (start 256–512 KB),
  moving swap base/size and bitmap accounting; use arena off (`0`) to preserve
  existing behavior.
- Implement the code-arena allocator with runtime admission: each live
  paged app gets a dynamically allocated contiguous page span (plus a
  free-on-exit path); no fixed per-process partition. Add the
  `MAX_PROC_SLOTS`/descriptor-pool decoupling and runtime resource
  admission check described in §3.1.3.1 as the OS-side companion, so the
  number of live apps is limited by actual resources rather than by a
  hard-coded `max_procs = 6` check.
- Add code page descriptor table, trap pattern filler, page manager
  (load from a simple backing: start with a test backing buffer in PSRAM
  or flash app-store extent), cache maintenance, single-core first,
  then two-core lock/IPI.
- Add ARM UsageFault / RISC-V illegal-instruction trap vectors routed to
  code dispatcher; keep data SMMU handlers unchanged.
- Extend SCL/test fixture to link a test app's RX text for the arena
  base, split RX/rodata/RW, page-pad ARM instructions, and place pages in
  backing store. Use a synthetic large-code test (extend `huge` or
  generated 8,000-function fixture) with tests:
  - every page faults once, executes correctly, reloads after
    eviction/refill, arbitrary offsets, loops across pages;
  - rodata/literal pools/unwind correct;
  - two cores concurrent code execution and page fills;
  - app exit frees span/restores arena.
- Integrate optional `UNIX_CODE_PAGED` / selection with `exec`; fallback
  to existing Flash XIP/fallback if arena unavailable; expose
  `code` stats in `free`/shell. (MVP done for the page-separated native
  fixture in §11; arbitrary layouts/general selection remain.)

## Phase 2 — Real backing store + guest + protection
- Add clean code backing on **flash app-store extent** (persistent, CRC,
  no SD fault handler I/O) and/or **SD code archive** (page manifest +
  cluster/sector map; lock-safe page read; prefetch/readahead for
  sequential pages); optional PSRAM code cache tier.
- Add code pages for guest apps via supervisor → Core 0 mailbox RPC.
- Add MPU/PMP read/execute protection where feasible; add CRC verification
  and fault diagnostics.
- Add LRU/eviction policy with active-page safety (initially
  load-on-demand/no reclaim until exit; then measure working sets and
  implement safe eviction/refill).
- Stress with `huge`/`mega` fixture, concurrent two-core apps, flash
  writes, SD swap contention, and host gate additions.

## Phase 3 — Beyond-arena code extension (choose based on workload)
- If needed: implement **Level 2A explicit overlay manager** with fixed
  overlay slots + app segmentation/linker manifest + pin rules; test
  huge cold code with explicit overlay calls.
- If truly transparent arbitrary code paging is required: prototype
  **Level 2B** on a tiny opt-in ABI (PIC/page-relocatable units, call
  gates, entry/exit pin hooks), or
- If portable/unbounded code is the goal: implement **Level 3 bytecode VM**
  over the existing data SMMU (bytecode as data in VRAM, interpreter in
  SRAM, optional JIT to Level-1 code arena).
- Dirty/JIT code writeback to code swap only with Phase 3 JIT work.

## Phase 4 — Hardening and documentation
- Extend `free`/`ps` diagnostics, `code` shell command, error messages,
  self-tests, host/Linux tests (portable code-manager logic), docs
  (`docs/TLB-SMMU-MIXT.md`, `docs/ABSTRACT.md`, `example.md`,
  `docs/dynamic_design.md`, `scl-tlb-smmu-synt.md`), and host gate.
- Measure and publish PSRAM/SD code-page latencies; tune prefetch/LRU and
  arena size; document exact limits and non-goals.

# 8. Decision matrix and rejected simplifications

| Tempting shortcut | Why it does not work / what to do instead |
|---|---|
| “Add code PTEs to the existing SMMU and let the MPU/PMP trap instruction fetch, then map a frame at the virtual address” | MPU/PMP do not translate addresses and there is no physical memory at `0x60000000`; setting PC/frame to a different address breaks PC-relative literals/branches/return addresses. Use identity executable arena + trap-stub page loading or VA bytecode VM. |
| “Make the VRAM window executable for code pages after mapping them as data” | VRAM addresses have no physical backing; XN/no-X must stay. Code cannot execute from VRAM. |
| “Put code in PSRAM swap and execute directly from the uncached alias” | Uncached alias is slow and intended for DMA; page changes need cache maintenance; code must execute from an executable physical arena; uncached alias can be used by the manager for writes, not CPU fetch. |
| “Use one MPU/PMP region per code page” | MPU/PMP have only a small fixed number of regions/entries (query `MPU_TYPE.DREGION`; current code reserves two for the data trap window; RISC-V PMP entry priority and locked entry 1 allow-all mask later entries). Use repeated trap opcodes in executable pages instead. |
| “Mark a whole code window XN and trap instruction fetch to page in arbitrary pages” | An instruction access fault tells you the virtual PC, but after loading into a different slot you cannot change the PC without breaking absolute addresses/returns; MPU/PMP has no translation. Only an identity arena (`PC` == real address) can transparently retry after replacing bytes at the same PC. |
| “Reuse the data SMMU fault handler directly for code faults” | Data handler decodes/emulates one load/store and advances PC; code handler must not emulate, must reload page bytes and return to the *same* PC, with instruction-cache maintenance and different locking/backing semantics. Share infrastructure, not the handler contract. |
| “Ignore rodata/literal pools in code pages” | Data reads from trap-stubbed pages do not fault and return garbage. Split RX text from R rodata/unwind; keep literals with code or move to fixed rodata; enforce page-boundary padding. |
| “Make all existing non-PIC ELF apps transparently page over arbitrary slots” | Needs PIC/relocation + function gates + active stack pinning + unwind/exception ABI changes; not compatible with current `-fno-pic` apps and prebuilt newlib/C++ runtime. Use explicit overlays (2A), a new opt-in ABI (2B), or bytecode (3). |
| “Use full instruction emulation because the trap hardware can trap every fetch” | Would require a complete Thumb-2/VFP and RV32IMAC interpreter/emulator; orders of magnitude slower and enormous complexity; only tiny debug use. |
| “Just increase Flash XIP app store / use SD file map for code” | Flash XIP already provides 12 MB code extension; SD file map is data, not executable. If the goal is larger/faster code with swap, use Level-1 arena with backing store; if Flash 12 MB is enough, keep XIP (no code faults, no PSRAM carve-out). |

# 9. Open questions to settle before coding

1. **Actual workload:** is the desired code extension (a) lazily paging
   code larger than PSRAM/SRAM but fitting a larger Flash/SD image,
   (b) executing code larger than any executable RAM arena, or (c) portable
   untrusted bytecode? The answer selects Level 1 vs 2A/2B vs 3.
2. **Arena size and PSRAM budget:** how much PSRAM fast-swap capacity can
   be traded for an executable code arena (ARM 1 MiB costs 256 usable swap
   slots; RISC-V same); whether ARM heap/app area/library windows can be
   adjusted; whether the arena should be configurable per profile/root.
3. **Backing store:** Flash app-store extent (fast, persistent, 12 MB,
   shared with XIP cache) vs PSRAM code store (fast, smaller, carve-out)
   vs SD archive (huge, ~1.2 ms per 4 KB, needs fault-safe sector path,
   prefetch).
4. **Eviction policy:** start with load-on-demand and no eviction until
   process exit (Level 1 MVP; zero address reuse), or implement LRU over
   fixed slots with active-page protection? Without reassigning slots,
   eviction only saves cache/backing latency, not arena space; confirm
   whether page-out is actually needed.
5. **Cache coherence:** determine whether the 16 KB XIP cache is shared or
   per-core for PSRAM cached alias, and design the exact maintenance/IPI
   sequence; verify on both roots and guests.
6. **Trap encodings:** ARM `UDF 0xDExx`/UsageFault vs another exception;
   RISC-V `0x0000` illegal vs `C.EBREAK` breakpoint/debug behavior; verify
   exact stacked PC/`mepc` and return-to-retry behavior on Hazard3 and
   Cortex-M33, including inside guest supervisors.
7. **Protection model:** whether apps ever become unprivileged; if not,
   MPU/PMP write protection is only cooperative/error detection. Decide
   how much PMP restructuring is acceptable on RISC-V.
8. **SD fault-handler path:** how to read a code page from FAT/raw SD
   inside an exception handler without deadlocking the FAT/SD mutex or
   data-swap lock; whether a dedicated raw code archive/code swap region
   with a precomputed cluster/LBA map is required.
9. **Flash XIP-off protocol:** ensure paged app threads cannot run on
   either core during flash writes; route code-manager calls away from
   flash transactions; test interrupts/NMI during flash writes.
10. **Size of code manager/trap entry:** will the new handler fit in
    SRAM/Flash without disturbing current headroom (ARM ~3 KB spare
    above the heap limit; RISC-V 53,968 B heap; page-table/arena budgets)? Which
    code is resident vs paged?
11. **Toolchain/linker effort:** how much SCL/linker work to implement
    three-way split, page-boundary padding, literal-pool placement and
    page-image manifests; whether a new ELF section attribute/flags or
    explicit linker option is needed.
12. **Security/integrity:** CRC/authentication of code pages from SD;
    writable/JIT code policy; code-page isolation between apps (currently
    only VRAM is isolated by ASID; SRAM/PSRAM are directly accessible to
    privileged apps).
13. **Dynamic process admission:** which upper bound should size the
    interrupt/trap-safe descriptor pool (e.g. `TLB_MAX_SPACES = 16`, or a
    new explicit `MAX_PROC_SLOTS`), how library windows and guest mailbox
    task IDs are decoupled from the process-slot index, and which
    resources (`sram_pool`, PSRAM heap, terminals, library windows, code
    arena pages) form the admission check. The target is OS-decided
    concurrency bounded by real resources, not hard-coded `max_procs = 6`.

# 10. Closing summary

- The existing data SMMU is a **software data-access emulator** over a
  physical-address-permission hardware trap; the RP2350 has **no
  instruction address translation** in its MPU/PMP.
- Therefore “same TLB/SMMU page tables, but for code” cannot be done
  literally. Code cannot execute from the VRAM window, and a PC cannot be
  silently redirected to a different physical frame.
- A practical **Level-1 code page cache** is feasible: put executable code
  in a fixed physical PSRAM/SRAM code arena, leave non-resident pages
  filled with repeated `UDF`/illegal instruction markers, and let the
  exception handler reload the page into the **same address**, clean/
  invalidate the XIP cache lines (using the upstream `psram-exec`
  recipe, with SRAM staging for Flash/SD sources), and return to the same
  PC. Give each logical page its own fixed slot address; split executable
  text from fixed `.rodata`/unwind data; ensure no instruction crosses a
  4 KB page; load only RX text pages on demand from Flash/PSRAM/SD
  backing. This gives native-speed code execution and clean demand
  paging/eviction, but total transparent code is bounded by the arena
  address range.
- To exceed the arena: use **explicit overlay slots** (practical, app/linker
  work) or a new **relocatable/PIC code-TLB ABI with call gates and stack
  pinning** (research-grade, not compatible with existing non-PIC apps).
- To get **unbounded, truly virtual code with existing data-SMMU swap**:
  store code as **bytecode/data** in the VRAM/SMMU pages and run an
  interpreter in SRAM, optionally JITting hot blocks into the Level-1
  executable arena; this is the semantically closest “code-vmem-smmu” at
  the cost of interpreter performance and a new toolchain target.
- Full instruction-fetch emulation is theoretically possible through the
  trap hardware but impractical for general native C/C++; it is rejected
  except for tiny teaching/debug use.
- Recommended next step is **Phase 0 hardware probes** focused on the
  still-untested pieces (trap opcode/exception return on both ISAs and
  guest supervisors, two-core coherence, page-boundary/rodata hazards,
  MPU/PMP priority, and timing with staging), building on the upstream
  `psram-exec` proof of cached-PSRAM execution and cache maintenance.
  Then build a **Level-1 MVP** with a configurable small PSRAM code arena,
  dynamically allocated per-app spans, and OS-decided runtime resource
  admission (not a hard-coded six-app cap) with clean backing store.
  Do not attempt transparent arbitrary native code paging or a
  VRAM-executable window.

# 11. Implementation status (`micro-os-tlb-smmu-code-reloc-dyn`)

This branch implements the Level-1 code-VMEM design end to end for the
supported single-module, page-separated `UNIX_CODE_PAGED` layout, including
the OS-side dynamic admission refactor. The rest of this document remains
the architectural reference.

Implemented:

- **Portable code-arena core:** `tlb_smmu/include/tlb_smmu/code_vmem.h`
  and `tlb_smmu/code_vmem.c` (kept outside `tlb_smmu/src/` so it runs from
  fixed Flash XIP instead of consuming the tight SRAM budget). It provides
  a fixed physical arena, dynamic contiguous per-app span allocation/free
  (`code_vmem_alloc_span[_at][_isa]`, per-span ARM/RISC-V trap stub ISA for
  mixed-ISA guests sharing one arena), repeated trap-stub fill for ARM
  (`0xDE00`) and RISC-V (`0x0000`), a per-page state machine (`FREE` /
  `STUBBED` / `LOADING` / `RESIDENT` / `FAULTED`), fault PC → page-in flow
  with read/install/verify callbacks, `code_vmem_mark_resident()` for fixed
  pages, `code_vmem_set_pinned()` / `can_evict`-guarded LRU eviction with a
  per-owner resident limit (`code_vmem_set_evict_limit`,
  `code_vmem_evict_lru`, `code_vmem_evict_page`), reentrant `BUSY`
  detection, `code_vmem_crc32()` (IEEE 802.3 nibble-table CRC), and per-arena
  statistics (faults, loads, failures, evictions, BUSY hits). `code_page_t`
  stays within the 16-byte metadata stride (13 bytes used, per-page ISA).
- **Host unit test:** `tests/code-vmem/test_code_vmem.c` and
  `tests/code-vmem/Makefile` (**191 checks**, 0 failed) cover initialisation,
  trap-stub fill, fault/page-in transitions, duplicate faults,
  multi-app admission/fragmentation/reuse, fixed-base spans, reentrant BUSY,
  read/install/verify failure paths, mark-resident/pinned LRU eviction,
  `can_evict`, overlay-window remapping/replacement/error validation,
  mixed-ISA spans and CRC-32 known vectors.
- **Runtime manager hooks and probe (compiled only when `CODE_ARENA_PAGES >
  0`):** `tests/rp2350-unix-lite/main.cpp` has the code-manager instance,
  Flash-XIP → 4 KB SRAM `s_code_stage` → cached PSRAM callbacks with XIP
  cache clean/invalidate and barriers, the ARM `tlb_usagefault_hook`
  (UsageFault vector hook, `USGFAULTENA` set by `tlb_mpu_install`), the
  RISC-V `tlb_code_fault_rv` hook called from `tlb_emulate_rv.c`, a BUSY
  retry loop, cycle-timed page-in statistics (`avg/max/last us`, busy retries,
  failure diagnostics), and shell commands `codetest` and
  `code [info|stats|limit <n>|evict <pid> [page]|reset]`. `free` reports the
  arena, resident/stubbed/faulted counts, fault timings/evictions/failures,
  active process slots and library-window use. With `code_arena_kb = 0` the
  runtime integration is compiled out and `code`/`codetest` print a disabled
  message (arena-off non-paged paths unchanged; RISC-V `--all`
  self-test passed 321/0/4 skipped).
- **Flash-backed persistent paged apps (`UNIX_CODE_PAGED`, slices 1–3):**
  `tests/rp2350-unix-lite/unix_abi.h` defines `UNIX_CODE_PAGED` (`1u << 1`).
  On the first `exec`, `paged_flash_spawn()` measures and stream-links the
  app directly from the FAT `byte_source` into a new app-store `FK_APP`
  extent with the SCL streamed split loader (`measure_split_set_no_init` /
  `load_split_set_stream_no_init`, `flash_code_sink`, transactions, normal
  directory/drop logic). The extent holds linked page images at `code_off`,
  initial globals at `data_off` and a persistent **per-page CRC-32 manifest**
  at `page_crc_off` (`page_crc_count = span_pages`). `flash_obj_hdr` (store
  format `dyn-share-objhdr-v5`) records `paged = 1`, `code_base`, `rx_pages`,
  `span_pages`, CRC manifest offset/count and needs; globals use a
  persistent PSRAM `Cache Data` block (`data_blk`/`data_bytes_mem`).
  `cache_lookup()`/`cache_current()` skip paged entries; `flash_check()`
  validates all paged bounds and every page CRC. Each Flash page-in verifies
  the manifest CRC before install (and `code_vm_verify_page` compares the
  installed bytes). Later `exec`s reuse the persistent entry and fixed
  `code_base` span via `code_vmem_alloc_span_at` (or build a new span/extent
  if that span is busy; the no-Flash PSRAM-backed `paged_load()` remains
  the fallback). `paged_elf_layout()` computes a general per-page bitmap
  (`fixed_map`) over SCL's packed sections: executable/fixed sections may
  appear in any order, multiple executable sections are supported, fixed
  `.rodata`/`.unix_needs`/exidx pages stay resident and pinned, and a page
  shared by executable and fixed bytes stays resident (safe, not
  demand-paged). Every function must still start on a 4 KB page boundary
  (fixtures build with `-O2 -ffunction-sections -falign-functions=4096` and
  `-falign` in the linker script). `elf_release()` frees the arena span,
  backing map and library window on exit; the Flash entry/Cache Data block
  stay cached for later runs. LRU eviction can reclaim RX pages of a
  single-threaded native paged app or a guest task blocked in its fault RPC
  (`code_vm_can_evict`); fixed pages are pinned; eviction refills on the
  next fault. The global code lock serializes staging, installs, span
  allocation/free and eviction across both cores; BUSY is retried in the
  fault handler and never reported as an app fault.
- **Guest paged apps (slice 4):** `RV_RPC_CODE_FAULT` (30) was added to the
  shared mailbox bridge (`guest_bridge.h` / `rv_bridge.h`). `arm_sup`
  handles UsageFault `UNDEFINSTR` (clearing CFSR/HFSR forced state) and
  forwards the stacked PC; `rv_sup` forwards illegal-instruction mcause
  2/3 `mepc`. Core 0's proxy answers with `code_handle_fault_pc()` and
  returns 1 only when the page was installed (the supervisor retries the
  same PC). Paged guest apps run on both roots through the same loader as
  native apps: a single arena can hold ARM and RISC-V spans with per-span
  trap-stub ISAs. Libraries are not paged yet: paged apps are single-module
  (the link error explicitly says so; normal cached/RAM apps keep full
  `.lib` support).
- **Level-2A explicit overlays (multi-image / beyond-arena support):**
  `unix_abi.h` version 2 adds `.overlay_pages`; a `UNIX_CODE_PAGED` main
  app reserves that many trailing pages of its span as a fixed overlay
  window. Overlay images are marked `UNIX_CODE_OVERLAY` (`1 << 2`),
  self-contained read-only page-separated code/rodata (no `.data`/`.bss`,
  no `.lib` imports), and all link for the same overlay-window address.
  `sys_overlay_load(name)` (new `unix_api_t` slot, libunix
  `sys_overlay_load`, guest RPC `RV_RPC_OVERLAY_LOAD = 31`) looks up or
  stream-links the overlay into its own Flash `FK_APP` entry (marked
  `overlay = 1`, store format `dyn-share-objhdr-v5`, same per-page CRC
  manifest), remaps the window with `code_vmem_remap_pages`, installs its
  fixed pages resident/pinned, and returns the overlay entry
  (`overlay_entry`, fallback `app_entry`). Switching discards the old image
  and releases its backing token; old overlay pointers become invalid.
  Guest overlay requests that need a Flash write park inside the
  supervisor's RPC wait loop on `sup_halt_req` so Core 0 can turn XIP off,
  then resume. Store/boot validation and `flash check` accept overlay entries
  and validate `span_pages + overlay_pages <= CODE_ARENA_PAGES`; main and
  overlay entries are kept in use while active (`code_overlay_extent`).
- **Fixtures and board tests:** `tests/rp2350-unix-mixt/paged/` builds
  `paged-arm.elf` / `paged-riscv.elf` (`paged.c`: direct `app_entry`,
  `page0`..`page7` + `app_entry`, 10 pages = 9 RX + 1 fixed),
  `paged-main-arm.elf` / `paged-main-riscv.elf` (`paged_main.c`: normal
  libunix `main(argc, argv)`/crt0/printf/string; ARM 20 pages = 19 RX +
  1 fixed, RISC-V 28 pages = 27 RX + 1 fixed), and the overlay family
  `paged-overlay-{arm,riscv}.elf` (5 base pages + an 8-page overlay window)
  with `paged-ovl-{a,b}-{arm,riscv}.elf` (8 pages each: 7 RX + 1 fixed
  rodata). The overlay fixture loads A, switches to B at the same window
  address, then swaps cached A back and prints `PAGED OVERLAY OK`; base + A
  + B are 21 logical pages (the PSRAM arena holds 128 pages; the same
  fixture on the no-PSRAM 16-page port proves true beyond-arena execution). `paged_main` supports an
  optional `wait` argument (prints `PAGED WAIT`, sleeps until
  `sys_should_stop()`) used by kill and arena-full tests. On both roots
  with the current `code_arena_kb = 512` configuration: `codetest` passes page-in/free;
  all four fixtures print `PAGED OK` / `PAGED MAIN OK` on first and cached
  runs; `code limit 4` forces LRU evictions and refill (18 evictions observed
  over the self-test); concurrent
  native+guest paged apps run and free their spans; `code evict <pid> 0`
  and killing a running paged app release span/backing/descriptor;
  arena-full admission rejects an extra concurrent paged app and leaves the
  arena/pool clean after `kill all`; `flash check` verifies CRC manifests;
  a reboot reuses the persistent Flash entries (stale entries from another
  build/root are dropped at boot before checking). With the four paged
  fixtures the full self-tests passed on ARM (**348 pass / 0 fail / 1
  skipped**) and RISC-V (**341 pass / 0 fail / 4 skipped**, exact skip count
  can vary with flash-cache state); with all ten paged+overlay fixtures the
  RISC-V self-test passed **351 pass / 0 fail / 4 skipped**. Both roots
  passed the board `--test` suites (19/19 mux; **54/54** shell with all ten
  paged+overlay fixtures, 52/52 with the four paged fixtures), including
  paged-kill and overlay A/B/A checks. Current all-ten-fixture images end at
  ARM `0x1028a784` / RISC-V `0x1029dc70`; the 92-file arena-off baseline ends
  at `0x1021d97c` / `0x1022ff20`.
- **Dynamic process admission and resources (slice 5):**
  `cmake/os-config.cmake` now emits `MAX_PROC_SLOTS = 16`,
  `TLB_MAX_THREAD_BINDS = 16 × (2 + uos_threads_per_proc)` (64) and
  `DL_EXIDX_MAX = 4 × 16` (64). `max_procs` is an optional cap (default 0 =
  OS-decided; configure accepts 0..16). Process descriptors are allocated
  from the SRAM pool per admission (`proc_desc_acquire`) and freed on reap
  (`proc_desc_release`), with the tiny `s_procs[16]` pointer table as the
  trap-safe index. Library windows are a runtime bitmap over
  `lib_area_kb / lib_window_kb` (8 × 64 KB default), allocated only when an
  app actually links `.lib` files, stored as `p->lib_win` (independent of
  slot index) and released with the process; `lib_area_kb` now only needs
  to be a multiple of `lib_window_kb` (≥1 window, ≤4096 KB). Guest mailbox
  task indices are allocated dynamically and decoupled from process slots
  (`guest_max_tasks` no longer needs to be ≥ `max_procs`; configure accepts
  1..11). Thread bind failures are checked and unwind cleanly; all partial
  allocations are released on spawn failure; stale Flash entries from another
  build/paged layout are dropped at boot. The `--all` self-test spawns 12
  concurrent `case` apps on both roots (12 × case blocks + descriptors fit
  the pool), and `free` prints active process slots and library-window use.
  The RISC-V main-thread stack is 12 KB (OS heap) to cover the streamed link
  and self-test call chain; ARM stays 16 KB.
- **Protection / integrity / limits:** page images are verified by CRC on
  every Flash page-in and by `flash check`; `.rodata`/fixed pages are pinned;
  shared XIP/PSRAM cache maintenance uses the documented clean+invalidate
  sequence with barriers; code pages live only in the physical executable
  PSRAM arena (never VRAM). The existing ARM guest MPU and RISC-V guest
  locked PMP keep the VRAM data window non-executable/trapped; native apps
  remain privileged so hardware W^X/isolation between apps is not enforced
  (an app can write its own physical SRAM/PSRAM), matching the existing
  security model (`code-vmem-smmu.md` §9.7). The reserved 4 KB PSRAM staging
  slot in `CODE_ARENA_META_KB` is still unused (active staging is the 4 KB
  SRAM buffer) and can be reclaimed later.

Not implemented (future work, outside this branch's slices):

1. General SCL three-way page-aware split/link support for arbitrary existing
   apps (automatic page-boundary padding/literal-pool placement beyond the
   explicit fixture rules) and persistent page manifests for `.lib` modules
   inside paged apps. The loader still requires the single-module,
   page-separated layout above and rejects other layouts.
2. PSRAM/SD code backing tiers beyond the Flash app-store extent (the Flash
   extent is the implemented persistent clean backing; SD code archives and
   PSRAM code cache tiers remain design-only in §3.1.5).
3. Privileged-app hardware write protection / unprivileged app model
   (needs an MPU/PMP per-app policy and loader alias, beyond the existing
   guest VRAM trap-window protections).
4. Reclaiming the unused 4 KB PSRAM staging slot in `CODE_ARENA_META_KB`;
   and further dynamic PSRAM/SRAM unified managers from
   `docs/dynamic_design.md` (PTY/ASID counts, elastic PSRAM regions).
