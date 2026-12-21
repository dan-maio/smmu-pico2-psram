# Big Data Access & Big Code Execution

_RP2350-UnixMixt dyn — architecture notes_

## 1. Big Data Access (Software MMU / libtlb_smmu)

**Core idea:** Trap every data access to a fake 256 MB virtual window (`0x60000000–0x6FFFFFFF`), translate it in software to a 4 KB SRAM frame, emulate the load/store, and resume at the next instruction.

> **Clear plain English:** The OS pretends there is a huge 256 MB block of memory. When a program reads or writes inside that block, the CPU stops, a small software handler works out which real 4 KB RAM page the access belongs to, performs the same read or write there, and then lets the program carry on with the next instruction.

### Hardware trap & emulation
`tlb_smmu/src/tlb_emulate.c`, `tlb_smmu/src/tlb_emulate_rv.c`

- **ARMv8-M MPU** (two overlapping `XN=1`, `AP=00` regions) or **RISC-V PMP** (entry 0 denies the window) traps every load/store/atomic to `0x60000000–0x6FFFFFFF`.
- The trap handler decodes the faulting instruction (Thumb-2/FPU or RV32IMAC), resolves the VA, executes the access against the backing SRAM frame, and advances PC.

> **Clear plain English:** The CPU's own protection hardware is set so that the 256 MB window is off-limits. Any load, store or atomic operation touching it raises a fault. The handler recognizes the instruction that caused the fault, does the equivalent memory access in the real backing page, and skips the instruction so execution resumes cleanly.

### Translation & paging
`tlb_smmu/src/tlb_core.c:19-254`, `tlb_smmu/src/tlb_core.c:690-889`

- **Soft-TLB:** per-core 32-entry (16 sets × 2 ways) ASID-tagged cache (~2.1 µs hit); no flush on thread switch, cross-core shootdowns serialized by SIO spinlock 31.
- **2-level page tables** (L1 → L2): 256 × 2 KB tables demand-allocated from PSRAM (`0x11000000`, 512 KB), backing up to 16 address spaces (`TLB_MAX_SPACES`).
- **SRAM frames & clock eviction:** 4 KB frames (`frames_kb = 128`, floor `frames_min_kb = 64` shared dynamically with the process SRAM pool). Second-chance clock evicts unpinned frames; clean direct/flash pages are dropped, dirty pages write back to swap.

> **Clear plain English:** The software MMU keeps a small cache of recent translations (the Soft-TLB) and a two-level map for the rest. Each map entry points a virtual 4 KB page at a real 4 KB SRAM page. When free SRAM pages are scarce, a clock-like eviction scan throws out pages nobody is using: clean ones can just be reloaded from Flash, dirty ones are saved to swap first.

### 2-tier swap
`tlb_smmu/src/backends/backend_tiered.c`, `tlb_smmu/src/ports/rp2350_uos_smp.cpp:53-113`

- **Tier 1 (fast):** QSPI PSRAM via uncached DMA alias (`0x15000000`, ~5.0–6.5 MB depending on root and `code_arena_kb`). Allocated first so hot working sets cause zero SD wear.
- **Tier 2 (cold):** 1 GB microSD raw Partition 2 (up to 262,144 × 4 KB slots; 32 KB bitmap at top of PSRAM).

> **Clear plain English:** When a page has to leave SRAM, it goes into the fastest spare storage first, which is PSRAM. Only when that is full does it spill to the microSD card. This keeps hot pages away from the slow, wear-sensitive SD card.

### Fast bulk & read-only data paths
`tests/rp2350-unix-lite/unix_abi.h:115-124`, `tests/rp2350-unix-lite/main.cpp:8044-8070`

- **Bulk block copy** (`sys_vread / sys_vwrite`): copies a whole tile/block between VRAM and a local SRAM stack buffer in one syscall instead of trapping per element (used by the 1000×1000 6.4 MB solver in `tests/rp2350-unix-mixt/solver/mat_arm.c:176-197`).
- **Flash data files (flash put):** `sys_flash_map()` returns a direct Flash XIP pointer; `sys_flash_mmap() / sys_flash_mmap_rw()` create read-only or private Copy-on-Write VRAM views (`TLB_SRC_DIRECT`, tested in `tests/rp2350-unix-mixt/fmap/fmap.c`).
- **IPC / shared lib data:** global named SHM (`0x6FF00000–0x6FFFFFFF`), `.unix_share` fixed-VA CoW library data (`0x6F000000–0x6FEFFFFF`), and cross-ISA `sys_atomic_add`.

> **Clear plain English:** Trapping every single array element would be slow, so programs can copy large blocks in one system call. Read-only data already stored in Flash can be read directly in place or mapped into the virtual window as read-only or copy-on-write pages. Shared memory and shared-library data have their own fixed virtual address ranges.

## 2. Big Code Execution (Flash XIP + Code-VMEM Arena + Overlays)

**Why code cannot use VRAM:** Instruction fetch cannot be transparently redirected to arbitrary physical frames without hardware address translation (emulating every fetch would be ~1000× slower). Therefore, code always executes natively at its real physical address via three paths:

> **Clear plain English:** Data accesses can be trapped and emulated because they are relatively rare, but every instruction fetch would need the same treatment, which would be roughly a thousand times slower. So code must live at the real address where the CPU can fetch it directly: in Flash or in an executable PSRAM arena.

### 1. Normal Big App — Flash XIP with Streamed Relocation (Default, up to 12 MB)

- Apps are relocatable ELF objects (`ET_REL`). On first exec (cache miss), the OS opens the ELF from FAT32 as a byte stream, measures code/data separately (`reloc::measure_split_set_no_init`), and streams relocated `.text/.rodata/unwind` sections directly into the 12 MB Flash app store (`0x10400000`) through a 4 KB sector sink (`reloc::load_split_set_stream_no_init`, SCL patch 0007) — no full-file RAM copy (`docs/psram_flash_apps_design.md:271-299`, `tests/rp2350-unix-lite/main.cpp:6520-6650`).
- Flash writes run from SRAM (`.text.ramfunc`) one 4 KB sector at a time while temporarily parking Core 1 and preserving QMI CS0/CS1 registers.
- Subsequent runs execute XIP straight from Flash; mutable globals live in PSRAM Cache Data (last 256 KB of `0x11080000` app area); stacks and heap come from the dynamic SRAM pool (ARM heap can spill to 1 MB PSRAM heap). A second concurrent instance (or `UNIX_CODE_IN_SRAM`) falls back to RAM loading.

> **Clear plain English:** An app file contains position-independent code plus a list of patches (relocations). On the first run, the loader reads the file as a stream, works out the final Flash address of each piece, and writes the already-patched code straight into Flash a sector at a time. After that, the app runs directly from Flash with no loading cost; only its writable variables and stack/heap need RAM.

#### More about SCL streamed relocation (patch 0007)

- **What SCL is:** SCL (Shared-Code Loader) is a freestanding C++ runtime loader; `scl::reloc` loads relocatable ELF objects (`ET_REL`) without an operating system, heap, `mmap`, or dynamic linker. Patch 0007 (`patches/SCL-shared-new/0007-reloc-streamed-split-set.patch`) adds `reloc::measure_split_set_no_init()` and `reloc::load_split_set_stream_no_init()`.
- **Measure without copying:** `measure_split_set_no_init()` reads ELF headers and section headers through random-access `loader::byte_source` views and returns exact code/data/unwind sizes without copying or allocating the image. The OS uses these numbers to allocate the Flash extent and PSRAM globals block.
- **Stream and relocate in chunks:** `load_split_set_stream_no_init()` fills and relocates one scratch-sized chunk at a time (`stream_options.scratch` ≥ 32 B), then hands the finished chunk to a `stream_sink` at its final run address. Code is delivered in strictly ascending, contiguous order — the sink cannot scatter, reorder, or overwrite — which maps directly onto the 4 KB Flash sector writer. No whole-code buffer is needed in RAM.
- **Two destinations:** non-writable sections (`.text`, `.rodata`, `.ARM.exidx`, `.ARM.extab`) stream to the Flash run address, while writable sections (`.data`, `.bss`, `.init_array`, `.fini_array`) are relocated into a RAM data area and `.bss` is zeroed. Exports and the sorted `.ARM.exidx` table are streamed/collected too; the caller supplies `exidx` scratch of 8 B per entry (4-byte aligned).
- **Sources & lifetime:** inputs implement random-access `read_at`. SCL has no I/O cache of its own, so the OS supplies the FAT sector-cached source or a Flash memory source, and must keep the source alive for later symbol/section queries (`module::source` preserves access to ELF metadata).
- **Limits & caller duties:** SCL stays freestanding (no heap) with `MAX_SECTIONS = 64` per module and `MAX_SET = 16` modules (app + at most 15 libraries); only non-PIC `ET_REL` and the supported ARM/RISC-V relocations are accepted (no GOT/TLS). The loader does not register unwind tables, run constructors/destructors, or commit/roll back the Flash store transaction — the OS does those around it.
- **Why it matters & validation:** streaming removes the old 256 KB RAM-code cap: cached app code is limited by the 12 MB Flash store instead. A host test compares streamed output byte-for-byte with the in-RAM split-set loader across ARM/RISC-V, `.ARM.exidx`, data, and the `huge` fixture (>300 KB code, >500 KB file); fallback RAM loads still use `load_split_set_no_init()` / `load_no_init()`.

> **Clear plain English:** SCL is the small runtime loader that understands relocatable ELF objects. Patch 0007 lets it work like a pipeline instead of reading the whole program into RAM: first it measures how much space is needed, then it reads, relocates and writes one small chunk at a time directly to Flash. The app's writable variables still go to RAM, and the caller remains responsible for the few things the loader deliberately does not do, such as running constructors and committing the Flash entry.

### 2. Demand-Paged Code Arena — UNIX_CODE_PAGED (Level 1)
`tlb_smmu/include/tlb_smmu/code_vmem.h`, `tlb_smmu/code_vmem.c`, `tests/rp2350-unix-lite/main.cpp:3541-3745`

- **Arena & descriptors:** an opt-in physical executable arena in cached PSRAM (`code_arena_kb = 512` → 128 × 4 KB pages in `os_config.json:88-91`), plus 16 B/page `code_page_t` descriptors and a 4 KB SRAM staging buffer (`s_code_stage`).
- **Trap-stub trick (no per-page MPU/PMP needed):** a paged app's contiguous arena span is pre-filled with 2-byte illegal opcodes (`0xDE00` ARM Thumb UDF, `0x0000` RISC-V illegal C-insn), so jumping to any instruction offset in a non-resident page traps.
- **Fault-to-resume path** (`code_vmem_fault`):
  1. CPU traps on the stub (ARM UsageFault / RISC-V illegal instruction; Core 1 guests forward the PC via `RV_RPC_CODE_FAULT`).
  2. OS copies the 4 KB page from the cached Flash `FK_APP` extent into SRAM `s_code_stage` and verifies its per-page CRC-32 manifest (`dyn-share-objhdr-v5`).
  3. `code_vm_install_page` copies SRAM → same physical PSRAM address, runs RP2350 XIP cache clean (op 3) + invalidate (op 2) per 8-byte line, executes barriers + `cpu_sync_i()`, and optionally read-back verifies.
  4. Handler returns without advancing PC — the instruction retries and runs at native speed.
- **Pinning & eviction:** fixed `.rodata` pages are installed upfront and pinned (`CODE_PAGE_FLAG_PINNED`); clean `.text` pages can be LRU-evicted back to trap stubs (controlled by code limit N, gated by `code_vm_can_evict` so multi-threaded active pages are never pulled out mid-flight).
- **Constraint:** every page keeps its fixed identity address in the arena, so the app's total span must fit `code_arena_kb`, functions cannot cross 4 KB boundaries, and `.lib` imports are not yet supported in paged apps.

> **Clear plain English:** Instead of keeping all of an app's code in executable RAM, the arena holds only the pages currently in use. Every page starts filled with an illegal instruction, so the first call into a not-yet-loaded page traps. The OS then copies that 4 KB page from its Flash copy into the PSRAM arena, checks its CRC, cleans the CPU cache, and restarts the same instruction — now it runs at full native speed.

> **Clear plain English (fault-to-resume step by step):** The hardware catches a jump into a dummy page, the operating system fetches the real page from Flash, verifies its checksum, refreshes the instruction cache, and returns to the same instruction, which now succeeds.

### 3. Explicit Overlays — UNIX_CODE_OVERLAY (Level 2A, Code > Arena)
`tlb_smmu/code_vmem.c:328-366`, `tests/rp2350-unix-mixt/paged/overlay_main.c`

- A paged base app reserves a fixed trailing window via `UNIX_APP_NEEDS(.flags = UNIX_CODE_PAGED, .overlay_pages = N)`.
- Separate self-contained read-only overlay ELFs (`UNIX_CODE_OVERLAY`, no `.data/.bss/.lib`) are each linked for that exact window address and cached in Flash with per-page CRCs.
- Calling `sys->overlay_load("ovl.elf")` calls `code_vmem_remap_pages()` to overwrite the window with trap stubs, rebind descriptors to the new overlay's Flash backing, install its pinned `.rodata`, and return its entry point. Old pointers into the previous overlay become invalid; executable overlay pages demand-page in on first call.

> **Clear plain English:** If one app has more code than the arena can hold at once, the app can reserve a fixed window and swap different self-contained code modules into that same window. Calling `overlay_load()` replaces the old module in that window — old function pointers into it are no longer valid — and the next call into the new module lazily loads its pages from Flash.

## Quick Summary & Code-Review Notes

| Need | Mechanism | Physical Limit | Runtime Cost |
|---|---|---|---|
| **Big RW data** | VRAM (`0x60000000`) + Soft-TLB + 2-tier PSRAM/SD swap | Up to 256 MB VA / 1 GB swap | ~2.1 µs/trap; avoid per-element traps via `sys_vread` / `sys_vwrite` |
| **Big RO data** | Flash data store (flash put) + `sys_flash_map` / `sys_flash_mmap[_rw]` | 12 MB Flash store | Native XIP (direct) or demand-loaded clean/CoW pages (VRAM) |
| **Big code (normal)** | Streamed SCL reloc → Flash XIP (`FK_APP`) | 12 MB Flash store | Native XIP (16 KB XIP cache); one-time flash write on miss |
| **Big code (paged)** | `UNIX_CODE_PAGED` trap-stub PSRAM arena + Flash backing | Arena size (`code_arena_kb`, default 512 KB) | Trap + CRC + 4 KB copy on first touch; native speed while resident |
| **Logical code > arena** | `UNIX_CODE_OVERLAY` fixed window + `sys_overlay_load()` | Base + 1 window ≤ arena; total overlays ≤ 12 MB Flash | Explicit switch cost + lazy page-in; RO code/rodata only |

> **Clear plain English:** This table is the cheat sheet: pick what you need (read/write data, read-only data, ordinary code, paged code, or more code than the arena holds), then read across to see how it is done, how large it can get, and what it costs at runtime.

### Implementation details verified in code

- **Staging path:** Flash → 4 KB SRAM (`s_code_stage`) → cached PSRAM avoids interleaving QMI CS0 (Flash) and CS1 (PSRAM) accesses, matching the hardware constraint.
- **Decoupling & concurrency:** `code_vmem.c` is cleanly decoupled from RP2350 hardware/locking (all I/O, cache maintenance, verification, and eviction safety are injected via `code_vmem_ops_t`), and `code_handle_fault_pc` handles concurrent dual-core faults cleanly via `CODE_FAULT_BUSY` spin-retry outside `tlb_port_lock()`.
- **Eviction safety:** `code_vm_can_evict()` conservatively blocks LRU eviction for multi-threaded native apps (avoiding cross-core stale-instruction races), while allowing eviction for single-threaded native apps and RPC-blocked Core 1 guests.

> **Clear plain English:** These notes confirm the design is realistic in the real code: the Flash-to-SRAM-to-PSRAM copy order respects the chip's bus limits, the portable arena logic is separated from RP2350-specific operations, dual-core faults are serialized safely, and page eviction is blocked when another thread might still be executing that page.
