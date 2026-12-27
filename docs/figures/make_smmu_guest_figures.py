#!/usr/bin/env python3
"""Generate 4 concise vector SVG diagrams for docs/tlb_smmu_monitor_guests.md.

Standard library only. Outputs to docs/figures/smmu_guide/.
"""
import pathlib

OUT = pathlib.Path(__file__).resolve().parent / "smmu_guide"
OUT.mkdir(parents=True, exist_ok=True)

FONT = "Noto Sans, DejaVu Sans, Helvetica, Arial, sans-serif"
MONO = "Noto Sans Mono, DejaVu Sans Mono, Menlo, monospace"

PAL = {
    "ink":      "#12263A",
    "muted":    "#5A6B7B",
    "border":   "#CBD6E2",
    "wash":     "#F6F9FB",
    "teal_f":   "#E4F4F5",
    "teal_s":   "#0E7C86",
    "blue_f":   "#E8F1FA",
    "blue_s":   "#2F6690",
    "amber_f":  "#FDF3E3",
    "amber_s":  "#B45309",
    "green_f":  "#E6F4E6",
    "green_s":  "#2E7D32",
    "purple_f": "#EFE9F9",
    "purple_s": "#6A4C93",
    "red_f":    "#FCEAEA",
    "red_s":    "#B03A3A",
    "gray_f":   "#F2F4F7",
    "gray_s":   "#7B8A99",
}


def esc(s: str) -> str:
    return (
        s.replace("&", "&amp;")
        .replace("<", "&lt;")
        .replace(">", "&gt;")
        .replace('"', "&quot;")
    )


class Svg:
    def __init__(self, w: int, h: int):
        self.w, self.h, self.items = w, h, []

    def add(self, raw: str):
        self.items.append(raw)

    def box(self, x, y, w, h, fill="#FFFFFF", stroke="#CBD6E2", rx=6, sw=1.4, dash=""):
        da = f' stroke-dasharray="{dash}"' if dash else ""
        self.add(
            f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" '
            f'rx="{rx}" fill="{fill}" stroke="{stroke}" stroke-width="{sw}"{da}/>'
        )

    def header_box(self, x, y, w, h, hdr_h, title, fill, stroke, hdr_fill, hdr_text="#FFFFFF", rx=6, title_size=11):
        self.box(x, y, w, h, fill=fill, stroke=stroke, rx=rx, sw=1.5)
        r = rx
        d = (
            f"M {x+r:.1f},{y:.1f} H {x+w-r:.1f} Q {x+w:.1f},{y:.1f} {x+w:.1f},{y+r:.1f} "
            f"V {y+hdr_h:.1f} H {x:.1f} V {y+r:.1f} Q {x:.1f},{y:.1f} {x+r:.1f},{y:.1f} Z"
        )
        self.add(f'<path d="{d}" fill="{hdr_fill}"/>')
        self.text(x + w / 2, y + hdr_h / 2 + 4, title, size=title_size, weight="bold", fill=hdr_text)

    def pill(self, x, y, w, h, label, fill, stroke, text_fill="#12263A", size=9.2, mono=False):
        self.box(x, y, w, h, fill=fill, stroke=stroke, rx=h / 2, sw=1.1)
        self.text(x + w / 2, y + h / 2 + size * 0.35, label, size=size, weight="bold", fill=text_fill, mono=mono)

    def text(self, x, y, s, size=11, anchor="middle", weight="normal", fill=PAL["ink"], mono=False):
        fam = MONO if mono else FONT
        self.add(
            f'<text x="{x:.1f}" y="{y:.1f}" font-family="{fam}" font-size="{size}" '
            f'text-anchor="{anchor}" font-weight="{weight}" fill="{fill}">{esc(s)}</text>'
        )

    def lines(self, x, y, lst, size=10, anchor="middle", first_bold=False, gap=1.35, fill=PAL["ink"], mono=False):
        n = len(lst)
        y0 = y - (n - 1) * size * gap / 2 + size * 0.35
        for i, s in enumerate(lst):
            w = "bold" if (first_bold and i == 0) else "normal"
            self.text(x, y0 + i * size * gap, s, size=size, anchor=anchor, weight=w, fill=fill, mono=mono)

    def arrow(self, x1, y1, x2, y2, stroke="#3B556E", sw=1.6, dash="", marker="arr"):
        da = f' stroke-dasharray="{dash}"' if dash else ""
        self.add(
            f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}" '
            f'stroke="{stroke}" stroke-width="{sw}"{da} marker-end="url(#{marker})"/>'
        )

    def path(self, d, stroke="#3B556E", sw=1.6, dash="", marker="arr", fill="none"):
        da = f' stroke-dasharray="{dash}"' if dash else ""
        mk = f' marker-end="url(#{marker})"' if marker else ""
        self.add(f'<path d="{d}" fill="{fill}" stroke="{stroke}" stroke-width="{sw}"{da}{mk}/>')

    def save(self, filename: str):
        defs = """<defs>
  <marker id="arr" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse"><path d="M0,1 L9,5 L0,9 z" fill="#3B556E"/></marker>
  <marker id="arr-teal" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse"><path d="M0,1 L9,5 L0,9 z" fill="#0E7C86"/></marker>
  <marker id="arr-amber" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse"><path d="M0,1 L9,5 L0,9 z" fill="#B45309"/></marker>
  <marker id="arr-purple" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse"><path d="M0,1 L9,5 L0,9 z" fill="#6A4C93"/></marker>
  <marker id="arr-green" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse"><path d="M0,1 L9,5 L0,9 z" fill="#2E7D32"/></marker>
  <marker id="arr-red" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse"><path d="M0,1 L9,5 L0,9 z" fill="#B03A3A"/></marker>
</defs>"""
        head = (
            f'<svg xmlns="http://www.w3.org/2000/svg" width="{self.w}" height="{self.h}" '
            f'viewBox="0 0 {self.w} {self.h}">\n{defs}\n'
            f'<rect width="{self.w}" height="{self.h}" fill="#FFFFFF"/>\n'
        )
        (OUT / filename).write_text(head + "\n".join(self.items) + "\n</svg>\n")


# ---------------------------------------------------------------------------
# Diagram 1: Software MMU + Soft-TLB Translation Pipeline
# ---------------------------------------------------------------------------
def fig_01_smmu_va_translation():
    s = Svg(920, 450)
    s.text(460, 25, "Software MMU & Soft-TLB Architecture (libtlb_smmu)", size=14, weight="bold")
    s.text(460, 43, "How a 32-bit virtual access in 0x60000000–0x6FFFFFFF traps, translates via per-core Soft-TLB or 2-level PSRAM tables, and emulates", size=10.2, fill=PAL["muted"])

    # Top bar: 32-bit Virtual Address Bit Split
    s.text(460, 68, "32-bit Virtual Address Split (256 MB Window = 65,536 x 4 KB Pages)", size=10.5, weight="bold")
    yva = 76
    parts = [
        (70, 140, "Bits 31..28 (4b)", "0x6 (Window)", PAL["red_f"], PAL["red_s"]),
        (210, 210, "Bits 27..20 (8b)", "L1 Index (0..255 = 1 MB each)", PAL["blue_f"], PAL["blue_s"]),
        (420, 210, "Bits 19..12 (8b)", "L2 Index (0..255 = 4 KB page)", PAL["purple_f"], PAL["purple_s"]),
        (630, 220, "Bits 11..0 (12b)", "Page Offset (0..4095 B)", PAL["teal_f"], PAL["teal_s"]),
    ]
    for px, pw, top, bot, f, st in parts:
        s.box(px, yva, pw, 44, fill=f, stroke=st, rx=3, sw=1.3)
        s.text(px + pw / 2, yva + 16, top, size=9, weight="bold", mono=True, fill=st)
        s.text(px + pw / 2, yva + 33, bot, size=9.2, fill=PAL["ink"])

    # Middle Row: Hardware Trap Fence -> Soft-TLB -> Page Table Walk -> Emulate
    y1 = 148
    # 1. Hardware Trap Fence
    s.header_box(24, y1, 200, 146, 28, "1. Hardware Trap Fence", fill=PAL["red_f"], stroke=PAL["red_s"], hdr_fill=PAL["red_s"], title_size=10.2)
    s.lines(124, y1 + 88, [
        "No hardware MMU exists!",
        "ARM: 2 overlapping MPU",
        "  regions (RLLLP, XN=1)",
        "RISC-V: PMP0 + PMPCFGM0",
        "  (traps M-mode & U-mode)",
        "Data faults only (no exec)"
    ], size=9.0, first_bold=True, gap=1.36)

    s.arrow(224, y1 + 73, 254, y1 + 73, stroke=PAL["red_s"], sw=1.8, marker="arr-red")

    # 2. Per-Core ASID Soft-TLB
    s.header_box(256, y1, 226, 146, 28, "2. Per-Core Soft-TLB (32 entries)", fill=PAL["purple_f"], stroke=PAL["purple_s"], hdr_fill=PAL["purple_s"], title_size=10.2)
    s.lines(369, y1 + 88, [
        "16 sets x 2 ways (LRU) / core",
        "Tag = (ASID[15:0] | VPN[15:0])",
        "No flush on context switch!",
        "Hit -> SRAM frame in ~2.1 µs",
        "Shootdown: direct under SIO",
        "  spinlock (zero IPI cost)"
    ], size=9.0, first_bold=True, gap=1.36)

    s.arrow(482, y1 + 73, 514, y1 + 73, stroke=PAL["amber_s"], sw=1.8, marker="arr-amber")
    s.text(498, y1 + 64, "Miss", size=8.5, weight="bold", fill=PAL["amber_s"])

    # 3. Lazy 2-Level Page Tables in PSRAM
    s.header_box(516, y1, 198, 146, 28, "3. Lazy 2-Level Walk", fill=PAL["blue_f"], stroke=PAL["blue_s"], hdr_fill=PAL["blue_s"], title_size=10.2)
    s.lines(615, y1 + 88, [
        "Tables live in PSRAM 512 KB",
        "L1 dir: 256 ptrs (2 KB slot)",
        "L2 table: 256 x 8 B PTEs",
        "VMAs: 85 entries on demand",
        "Try private ASID first, then",
        "  fallback to ASID 0 (SHM)"
    ], size=9.0, first_bold=True, gap=1.36)

    s.arrow(714, y1 + 73, 738, y1 + 73, stroke=PAL["green_s"], sw=1.8, marker="arr-green")

    # 4. Instruction Emulator
    s.header_box(740, y1, 156, 146, 28, "4. Emulate & Return", fill=PAL["green_f"], stroke=PAL["green_s"], hdr_fill=PAL["green_s"], title_size=10.2)
    s.lines(818, y1 + 88, [
        "tlb_emulate(_rv).c",
        "ARM Thumb-16/32,",
        "  VFP, LDREX/STREX",
        "RV32I/C + RV32A",
        "  AMO / LR / SC",
        "Advance PC & return"
    ], size=9.0, first_bold=True, gap=1.36)

    # Fast hit bypass arrow over step 3
    s.path("M 369,294 V 316 H 818 V 296", stroke=PAL["green_s"], sw=1.8, marker="arr-green")
    s.pill(512, 306, 178, 20, "Soft-TLB Hit: skips walk (~2.1 µs)", fill=PAL["green_f"], stroke=PAL["green_s"], text_fill=PAL["green_s"], size=8.6)

    # Bottom bar: 256 MB Virtual Window Regions & Exclusive Monitor
    s.box(24, 344, 872, 90, fill=PAL["wash"], stroke=PAL["border"], rx=7, sw=1.2)
    s.text(460, 364, "Virtual Address Space Layout (Per-Process Private ASID + Global Named SHM)", size=10.8, weight="bold")

    regs = [
        (40, 390, "0x60000000 – 0x6EFFFFFF  (240 MB Private)", "Per-ASID auto mmap() / vmalloc / flash_mmap (CoW or anon)", PAL["blue_f"], PAL["blue_s"]),
        (442, 232, "0x6F000000 – 0x6FEFFFFF (15 MB)", "Fixed-VA Shared Libs (TLB_MAP_LIB)", PAL["teal_f"], PAL["teal_s"]),
        (686, 194, "0x6FF00000 – 0x6FFFFFFF (1 MB)", "16 Global SHM (ASID 0, cross-ISA!)", PAL["amber_f"], PAL["amber_s"]),
    ]
    for rx, rw, rt, rd, rf, rs in regs:
        s.box(rx, 376, rw, 46, fill=rf, stroke=rs, rx=4, sw=1.2)
        s.text(rx + rw / 2, 393, rt, size=8.8, weight="bold", mono=True, fill=rs)
        s.text(rx + rw / 2, 411, rd, size=8.5, fill=PAL["ink"])

    s.save("01_smmu_va_translation.svg")


# ---------------------------------------------------------------------------
# Diagram 2: Elastic SRAM Arena & 2-Tier Swap Hierarchy
# ---------------------------------------------------------------------------
def fig_02_arena_and_swap():
    s = Svg(920, 415)
    s.text(460, 25, "Elastic SRAM Arena & Two-Tier Swap Hierarchy (SRAM -> PSRAM -> microSD)", size=14, weight="bold")
    s.text(460, 43, "One unified SRAM arena dynamically lends frames to apps; evicted dirty pages spill to fast PSRAM first, then cold microSD", size=10.2, fill=PAL["muted"])

    # Left: Unified SRAM Arena
    s.header_box(24, 64, 300, 326, 30, "Unified SRAM Arena (s_sram)", fill=PAL["green_f"], stroke=PAL["green_s"], hdr_fill=PAL["green_s"], title_size=11)
    s.text(174, 110, "388 KB ARM (97 frames) | 344 KB RV (86 frames)", size=9.2, weight="bold", fill=PAL["ink"])

    # Floor box
    s.box(40, 124, 268, 66, fill="#FFFFFF", stroke=PAL["teal_s"], rx=5, sw=1.4)
    s.text(174, 142, "Guaranteed SMMU Floor (64 KB = 16 frames)", size=9.5, weight="bold", fill=PAL["teal_s"])
    s.lines(174, 168, [
        "frames_min_kb = 64: NEVER lent to pool",
        "Guarantees fault handler always makes progress"
    ], size=8.6, fill=PAL["muted"])

    # Elastic middle
    s.box(40, 200, 268, 96, fill=PAL["amber_f"], stroke=PAL["amber_s"], rx=5, sw=1.4, dash="5 3")
    s.text(174, 218, "Elastic Shared Region (up to 324 / 280 KB)", size=9.5, weight="bold", fill=PAL["amber_s"])
    s.lines(174, 258, [
        "• Idle OS -> SMMU uses ALL 97 / 86 frames!",
        "• App exec -> tlb_frames_lend() evicts & lends",
        "  4 KB frames for stacks, heaps, descriptors",
        "• App exit -> frames immediately return to TLB"
    ], size=8.6, gap=1.35)

    # Poison integrity bar
    s.box(40, 306, 268, 70, fill="#FFFFFF", stroke=PAL["border"], rx=5)
    s.text(174, 324, "Runtime Integrity Checks (TLB_POISON_FREE)", size=9.2, weight="bold", fill=PAL["ink"])
    s.lines(174, 352, [
        "Freed frames tagged & poisoned (4 KB pattern);",
        "re-allocation verifies zero silent corruption."
    ], size=8.5, fill=PAL["muted"])

    # Right: 2-Tier Swap & Eviction Engine
    # Clock eviction card
    s.header_box(366, 64, 232, 142, 30, "Clock Eviction (frame_alloc_l)", fill=PAL["purple_f"], stroke=PAL["purple_s"], hdr_fill=PAL["purple_s"], title_size=10.5)
    s.lines(482, 148, [
        "Second-chance clock sweep",
        "over unpinned, unlent frames:",
        "1. Skip ACCESSED (clear bit)",
        "2. Shoot down both cores' TLBs",
        "3. Clean page -> drop (0 I/O!)",
        "4. Dirty page -> write to swap"
    ], size=9.0, gap=1.34)

    s.arrow(324, 140, 364, 140, stroke=PAL["purple_s"], sw=1.8, marker="arr-purple")

    # Tier 1: PSRAM Swap
    s.header_box(634, 64, 262, 142, 30, "Swap Tier 1: Fast QSPI PSRAM", fill=PAL["blue_f"], stroke=PAL["blue_s"], hdr_fill=PAL["blue_s"], title_size=10.5)
    s.lines(765, 148, [
        "5.5 MiB ARM (1,400 x 4 KB slots)",
        "6.5 MiB RISC-V (1,656 slots)",
        "125 MHz QMI + 32-bit RP2350 DMA",
        "~71 µs write / ~89 µs read (~50 MB/s)",
        "Allocated FIRST -> zero SD wear",
        "Top 32 KB holds global swap bitmap"
    ], size=8.9, gap=1.34)

    s.arrow(598, 135, 632, 135, stroke=PAL["blue_s"], sw=1.8, marker="arr")

    # Tier 2: microSD Swap
    s.header_box(634, 240, 262, 150, 30, "Swap Tier 2: 1 GB Cold microSD", fill=PAL["red_f"], stroke=PAL["red_s"], hdr_fill=PAL["red_s"], title_size=10.5)
    s.lines(765, 326, [
        "MBR Partition 2 (raw sectors)",
        "Up to 262,144 total 4 KB slots",
        "SPI1 @ 41.66 MHz (default) or",
        "  opt-in PIO0 4-bit SDIO",
        "Spills here ONLY when PSRAM full",
        "GP5 LED lights during SD swap I/O"
    ], size=8.9, gap=1.34)

    s.arrow(765, 206, 765, 238, stroke=PAL["red_s"], sw=1.8, marker="arr-red")
    s.pill(694, 213, 142, 18, "PSRAM Tier 1 Full", fill=PAL["red_f"], stroke=PAL["red_s"], text_fill=PAL["red_s"], size=8.2)

    # Bottom-middle: Backend summary
    s.header_box(366, 240, 232, 150, 30, "backend_tiered.c (Zero-Copy)", fill=PAL["teal_f"], stroke=PAL["teal_s"], hdr_fill=PAL["teal_s"], title_size=10.5)
    s.lines(482, 326, [
        "Presents PSRAM + microSD as",
        "one flat swap address space:",
        "• offset < fast_size -> PSRAM",
        "• offset >= fast_size -> microSD",
        "tlb_prepare_l() runs swap I/O",
        "  with spinlock released (SMP!)"
    ], size=8.9, gap=1.34)

    s.arrow(482, 206, 482, 238, stroke=PAL["teal_s"], sw=1.6, marker="arr-teal")
    s.arrow(598, 315, 632, 315, stroke=PAL["teal_s"], sw=1.6, marker="arr-teal")

    s.save("02_arena_and_swap.svg")


# ---------------------------------------------------------------------------
# Diagram 3: OS Monitor, Dual-Root SMP & Dynamic Core 1 ISA Hot-Switch
# ---------------------------------------------------------------------------
def fig_03_os_monitor_dual_root():
    s = Svg(920, 445)
    s.text(460, 25, "OS Monitor: Dual-Root SMP, User-Mode Sandboxing & Dynamic Core 1 ISA Switch", size=14, weight="bold")
    s.text(460, 43, "One OS binary boots as ARM or RISC-V SMP; launching an opposite-ISA app hot-switches Core 1 on the fly", size=10.2, fill=PAL["muted"])

    # Left state: Normal Native SMP
    s.header_box(24, 66, 376, 240, 30, "Mode A: Native Dual-Core SMP (Normal State)", fill=PAL["blue_f"], stroke=PAL["blue_s"], hdr_fill=PAL["blue_s"], title_size=10.8)
    s.text(212, 112, "ARCHSEL = 0x0 (ARM+ARM)  or  0x3 (RV32+RV32)", size=9.2, mono=True, weight="bold", fill=PAL["blue_s"])

    s.box(40, 126, 162, 108, fill="#FFFFFF", stroke=PAL["blue_s"], rx=5)
    s.lines(121, 180, [
        "Core 0 (Root ISA)",
        "µOS++ IIIe SMP",
        "Shell + Loader +",
        "Native App Threads",
        "MPU/PMP Trap Active"
    ], size=9.0, first_bold=True, gap=1.35)

    s.box(222, 126, 162, 108, fill="#FFFFFF", stroke=PAL["blue_s"], rx=5)
    s.lines(303, 180, [
        "Core 1 (Root ISA)",
        "µOS++ IIIe SMP",
        "Native App Threads",
        "Unpinned (AFF=0+1)",
        "MPU/PMP Trap Active"
    ], size=9.0, first_bold=True, gap=1.35)

    s.box(40, 246, 344, 46, fill=PAL["wash"], stroke=PAL["border"], rx=4)
    s.lines(212, 269, [
        "Shared Ready Queue + IPI (ARM: SIO FIFO | RV32: CLINT msip)",
        "Flash writes park Core 1 in SRAM via cpu_online(1, false)"
    ], size=8.7, gap=1.35)

    # Center transitions
    s.arrow(402, 146, 518, 146, stroke=PAL["amber_s"], sw=2.0, marker="arr-amber")
    s.box(408, 94, 104, 46, fill=PAL["amber_f"], stroke=PAL["amber_s"], rx=4, sw=1.1)
    s.lines(460, 117, ["exec guest", "core1_enter", "_guest()"], size=8.5, first_bold=True, gap=1.22, fill=PAL["amber_s"])

    s.arrow(518, 224, 402, 224, stroke=PAL["green_s"], sw=2.0, marker="arr-green")
    s.box(408, 232, 104, 46, fill=PAL["green_f"], stroke=PAL["green_s"], rx=4, sw=1.1)
    s.lines(460, 255, ["last guest exits", "core1_leave", "_guest()"], size=8.5, first_bold=True, gap=1.22, fill=PAL["green_s"])

    # Right state: Mixed-ISA Mode
    s.header_box(520, 66, 376, 240, 30, "Mode B: Mixed-ISA Execution (Guest Active)", fill=PAL["purple_f"], stroke=PAL["purple_s"], hdr_fill=PAL["purple_s"], title_size=10.8)
    s.text(708, 112, "ARCHSEL = 0x2 (ARM+RV32)  or  0x1 (RV32+ARM)", size=9.2, mono=True, weight="bold", fill=PAL["purple_s"])

    s.box(536, 126, 162, 108, fill="#FFFFFF", stroke=PAL["blue_s"], rx=5)
    s.lines(617, 180, [
        "Core 0 (Root ISA)",
        "Runs ALL native apps",
        "  (cpu_online(1)=false)",
        "+ guest-proxy thread",
        "Owns libtlb_smmu"
    ], size=9.0, first_bold=True, gap=1.35)

    s.box(718, 126, 162, 108, fill=PAL["amber_f"], stroke=PAL["amber_s"], rx=5, sw=1.4)
    s.lines(799, 180, [
        "Core 1 (Guest ISA!)",
        "rv_sup (0x2007C000)",
        "or arm_sup (0x2007A000)",
        "Up to 6 guest tasks",
        "XIP Flash code fetch"
    ], size=9.0, first_bold=True, gap=1.35)

    s.box(536, 246, 344, 46, fill="#FFFFFF", stroke=PAL["purple_s"], rx=4)
    s.lines(708, 269, [
        "1 KB SRAM RPC Mailbox @ 0x2007F000 (rv_bridge_t)",
        "Core 1 reset via PSM_FRCE_OFF + SIO FIFO boot ROM launch"
    ], size=8.7, gap=1.35)

    # Bottom Panel: User-Mode Monitor (exec -u)
    s.box(24, 326, 872, 102, fill=PAL["teal_f"], stroke=PAL["teal_s"], rx=7, sw=1.3)
    s.text(460, 346, "Hardware User-Mode Monitor (exec -u / user_mode.hpp) — Native App Isolation", size=11, weight="bold", fill=PAL["teal_s"])

    uboxes = [
        (40, 264, "Unprivileged Hardware Mode", "ARM: CONTROL.nPRIV=1 + PSPLIM + MPU\nRV32: U-mode + PMP (entries 2..6)"),
        (320, 276, "Strict Memory Whitelist", "Allowed: Flash R-X + own heap/stack/globals\nDenied: OS SRAM, peripherals, other apps -> Fault"),
        (612, 268, "Dual-Stack Syscall Gate", "App stack (usp) -> svc / ecall -> user_gate\nSwitches to OS kstack; verifies caller address"),
    ]
    for ux, uw, ut, ud in uboxes:
        s.box(ux, 358, uw, 58, fill="#FFFFFF", stroke=PAL["teal_s"], rx=5)
        s.text(ux + uw / 2, 375, ut, size=9.4, weight="bold", fill=PAL["ink"])
        ul = ud.split("\n")
        s.text(ux + uw / 2, 392, ul[0], size=8.5, fill=PAL["muted"])
        s.text(ux + uw / 2, 405, ul[1], size=8.5, fill=PAL["muted"])

    s.save("03_os_monitor_dual_root.svg")


# ---------------------------------------------------------------------------
# Diagram 4: Cross-ISA Guest Execution & 1 KB SRAM RPC Mailbox
# ---------------------------------------------------------------------------
def fig_04_guest_mailbox_rpc():
    s = Svg(920, 460)
    s.text(460, 25, "Cross-ISA Guest Execution: Core 1 Supervisor, 1 KB Mailbox & Core 0 Proxy", size=14, weight="bold")
    s.text(460, 43, "How opposite-ISA apps share the exact same 256 MB VRAM, 1 MB SHM, FAT32 files, PTYs, and growing heaps", size=10.2, fill=PAL["muted"])

    # Left: Core 1 Guest Supervisor
    s.header_box(24, 66, 286, 372, 30, "Core 1: Guest Supervisor (SRAM)", fill=PAL["amber_f"], stroke=PAL["amber_s"], hdr_fill=PAL["amber_s"], title_size=10.8)
    s.text(167, 112, "rv_sup (8 KB @ 0x2007C000 + Flash XIP C++ RT)", size=8.6, weight="bold", fill=PAL["ink"])
    s.text(167, 126, "or arm_sup (20 KB @ 0x2007A000)", size=8.6, fill=PAL["muted"])

    s.box(38, 138, 258, 72, fill="#FFFFFF", stroke=PAL["amber_s"], rx=5)
    s.text(167, 155, "Cooperative Multi-Task Scheduler", size=9.6, weight="bold", fill=PAL["amber_s"])
    s.lines(167, 184, [
        "Runs up to 6 concurrent guest tasks (guest_max_tasks)",
        "Each task has own SRAM stack, heap, Flash XIP code",
        "Runs .init_array / .fini_array & C++ unwind tables"
    ], size=8.5, gap=1.32)

    s.box(38, 222, 258, 78, fill="#FFFFFF", stroke=PAL["red_s"], rx=5)
    s.text(167, 239, "Local Hardware Trap Catcher", size=9.6, weight="bold", fill=PAL["red_s"])
    s.lines(167, 271, [
        "Catches 0x60000000–0x6FFFFFFF faults on Core 1",
        "Decodes RV32I/C/A or ARM Thumb/VFP/LDREX",
        "Turns access into RV_RPC_VMEM_READ/WRITE/AMO",
        "Unhandled fault -> abort ONLY that task (exit -99)"
    ], size=8.5, gap=1.32)

    s.box(38, 312, 258, 54, fill="#FFFFFF", stroke=PAL["blue_s"], rx=5)
    s.text(167, 329, "Native Guest unix_api_t + Growing Heap", size=9.5, weight="bold", fill=PAL["blue_s"])
    s.lines(167, 350, [
        "Syscalls -> RV_RPC_CALL | malloc OOM -> RV_RPC_HEAP_GROW"
    ], size=8.4)

    s.box(38, 376, 258, 50, fill=PAL["wash"], stroke=PAL["border"], rx=5)
    s.text(167, 394, "Flash-Write Safe Parking (in SRAM)", size=9.3, weight="bold", fill=PAL["ink"])
    s.text(167, 412, "Sees sup_halt_req -> sets sup_halted & spins in SRAM", size=8.4, fill=PAL["muted"])

    # Middle: 1 KB Shared SRAM Mailbox
    mx = 342
    mw = 236
    s.header_box(mx, 66, mw, 372, 30, "1 KB Mailbox @ 0x2007F000", fill=PAL["purple_f"], stroke=PAL["purple_s"], hdr_fill=PAL["purple_s"], title_size=10.8)
    s.text(mx + mw / 2, 112, "rv_bridge_t (identical layout both ISAs)", size=8.8, mono=True, fill=PAL["purple_s"])

    mblocks = [
        ("Control & Health (32 B)", ["sup_alive ('RV32'/'ARM3')", "sup_halt_req / sup_halted", "fault_count, bad_mcause/va"], 62),
        ("Task Slots: tasks[6] (6 x 84 B)", ["code_addr, entry_off, arg", "stack_lo/top, heap_lo/hi", "init/fini/exidx, lib_hdr", "cmd, state, exit_code, stop_req"], 96),
        ("Single-Outstanding RPC Channel", ["rpc_req_seq -> Core 1 bumps", "rpc_ack_seq -> Core 0 bumps", "rpc_slot, rpc_op, a0..a3", "rpc_ret, rpc_out (dmb/fence)"], 96),
    ]
    my = 126
    for mt, ml, mh in mblocks:
        s.box(mx + 12, my, mw - 24, mh, fill="#FFFFFF", stroke=PAL["purple_s"], rx=5, sw=1.2)
        s.text(mx + mw / 2, my + 16, mt, size=9.2, weight="bold", fill=PAL["ink"])
        s.lines(mx + mw / 2, my + mh / 2 + 9, ml, size=8.4, gap=1.32, fill=PAL["muted"])
        my += mh + 12

    # Bi-directional RPC arrows between Core 1 <-> Mailbox <-> Core 0
    s.arrow(310, 260, 340, 260, stroke=PAL["amber_s"], sw=1.8, marker="arr-amber")
    s.arrow(340, 342, 310, 342, stroke=PAL["purple_s"], sw=1.8, marker="arr-purple")
    s.arrow(578, 260, 608, 260, stroke=PAL["purple_s"], sw=1.8, marker="arr-purple")
    s.arrow(608, 342, 578, 342, stroke=PAL["teal_s"], sw=1.8, marker="arr-teal")

    # Right: Core 0 Root Proxy Thread
    rx = 610
    rw = 286
    s.header_box(rx, 66, rw, 372, 30, "Core 0: guest-proxy Thread (Root OS)", fill=PAL["teal_f"], stroke=PAL["teal_s"], hdr_fill=PAL["teal_s"], title_size=10.8)
    s.text(rx + rw / 2, 112, "Unpinned µOS++ thread (burst up to 16 RPCs)", size=8.8, weight="bold", fill=PAL["ink"])

    rblocks = [
        ("1. Harvest Finished Tasks", ["Watches tasks[t].state == DONE", "Copies exit_code / fault sig_va", "Sets p->done = true; wakes wait()"], PAL["green_f"], PAL["green_s"], 70),
        ("2. Serve VRAM & SHM RPCs", ["Binds guest's p->space (ASID)", "VMEM_READ/WRITE/AMO -> libtlb_smmu", "MMAP / MUNMAP / SHM_OPEN (cross-ISA!)", "FLASH_MAP / FLASH_MMAP (XIP / CoW)"], PAL["blue_f"], PAL["blue_s"], 92),
        ("3. Serve OS & Memory RPCs", ["RV_RPC_CALL -> PTY, pipes, FAT32 files", "RV_RPC_HEAP_GROW -> allocates up to", "  4 extra regions (SRAM -> PSRAM heap)", "Bumps rpc_ack_seq -> wakes Core 1!"], PAL["teal_f"], PAL["teal_s"], 92),
    ]
    ry = 132
    for rt, rl, rf, rs, rh in rblocks:
        s.box(rx + 14, ry, rw - 28, rh, fill=rf, stroke=rs, rx=5, sw=1.2)
        s.text(rx + rw / 2, ry + 16, rt, size=9.4, weight="bold", fill=rs)
        s.lines(rx + rw / 2, ry + rh / 2 + 8, rl, size=8.5, gap=1.32, fill=PAL["ink"])
        ry += rh + 14

    s.save("04_guest_mailbox_rpc.svg")


# ---------------------------------------------------------------------------
# Diagram 5: Thin Host-Linux Compatibility Shim (unix_host.h)
# ---------------------------------------------------------------------------
def fig_05_linux_host_shim():
    s = Svg(920, 405)
    s.text(460, 25, "Running RP2350-UnixMixt Apps Natively on Linux via host/unix_host.h", size=14, weight="bold")
    s.text(460, 43, "A thin header-only shim maps libunix syscalls, VRAM, SHM, threads, and flash files onto standard Linux POSIX APIs", size=10.2, fill=PAL["muted"])

    # Left: App using libunix API
    s.header_box(24, 68, 224, 314, 30, "Same App Source (C / C++)", fill=PAL["blue_f"], stroke=PAL["blue_s"], hdr_fill=PAL["blue_s"], title_size=10.8)
    apis = [
        ("mmap / sys_vmalloc", "Virtual memory & bulk data"),
        ("sys_vread / sys_vwrite", "VRAM buffer copy helpers"),
        ("sys_shm_open / close", "Named cross-process SHM"),
        ("sys_thread_create / join", "Multi-threaded solvers / IPC"),
        ("sys_atomic_add", "Lock-free counters / rings"),
        ("sys_flash_map / mmap", "Read-only / CoW data files"),
        ("sys_should_stop / files", "Graceful stop & 8.3 files"),
    ]
    ay = 108
    for fn, desc in apis:
        s.box(36, ay, 200, 33, fill="#FFFFFF", stroke=PAL["blue_s"], rx=4, sw=1.1)
        s.text(136, ay + 13, fn, size=8.6, weight="bold", mono=True, fill=PAL["ink"])
        s.text(136, ay + 26, desc, size=8.0, fill=PAL["muted"])
        ay += 38

    # Middle: unix_host.h shim
    mx = 282
    mw = 288
    s.header_box(mx, 68, mw, 314, 30, "host/unix_host.h (#ifdef __linux__)", fill=PAL["green_f"], stroke=PAL["green_s"], hdr_fill=PAL["green_s"], title_size=10.8)
    maps = [
        ("host_mmap(): drops MAP_FIXED, adds PRIVATE", "Linux HW MMU (normal process VA)"),
        ("memcpy() / malloc() / free()", "Direct native RAM (zero trap)"),
        ("shm_open(\"/unixmixt_...\") + MAP_SHARED", "/dev/shm (real multi-process IPC!)"),
        ("pthread_create() / pthread_join()", "Linux kernel threads (up to 8)"),
        ("__atomic_fetch_add(..., SEQ_CST)", "Native x86_64 / ARM64 atomics"),
        ("fopen(cwd) + malloc / mmap + mprotect", "Local files stand in for Flash store"),
        ("SIGINT/SIGTERM + 8.3 name -> FOO.BAR", "Standard signals & local cwd files"),
    ]
    my = 108
    for l1, l2 in maps:
        s.box(mx + 12, my, mw - 24, 33, fill="#FFFFFF", stroke=PAL["green_s"], rx=4, sw=1.1)
        s.text(mx + mw / 2, my + 13, l1, size=8.3, weight="bold", mono=True, fill=PAL["green_s"])
        s.text(mx + mw / 2, my + 26, l2, size=8.0, fill=PAL["muted"])
        s.arrow(248, my + 16, mx + 10, my + 16, stroke=PAL["green_s"], sw=1.3, marker="arr-green")
        my += 38

    # Right: What Linux tests vs Board-only
    rx = 604
    rw = 292
    s.header_box(rx, 68, rw, 152, 30, "Verified on Linux Host (Seconds)", fill=PAL["teal_f"], stroke=PAL["teal_s"], hdr_fill=PAL["teal_s"], title_size=10.5)
    s.lines(rx + rw / 2, 160, [
        "make -C tests/rp2350-unix-mixt/host test",
        "• 44/44 checks: C/C++ apps, 1000x1000 solvers",
        "• Multi-process SHM (shm_cpp, tsnd <-> trcv)",
        "• Shared libs as .so (cycles, C++ EH, -rdynamic)",
        "• Fast regression gate before flashing board!"
    ], size=8.8, first_bold=True, gap=1.38)

    s.header_box(rx, 236, rw, 146, 30, "Board-Only (Not Emulated on Linux)", fill=PAL["amber_f"], stroke=PAL["amber_s"], hdr_fill=PAL["amber_s"], title_size=10.5)
    s.lines(rx + rw / 2, 326, [
        "./shell.sh --root arm|riscv --test",
        "• Soft-MMU traps, CoW, 2-tier PSRAM/SD swap",
        "• Flash XIP streaming & power-cut directory test",
        "• Core 1 ARCHSEL ISA switch & guest RPC mailbox",
        "• Hardware MPU/PMP user mode (exec -u)"
    ], size=8.8, first_bold=True, gap=1.38)

    s.arrow(mx + mw, 154, rx - 2, 154, stroke=PAL["teal_s"], sw=1.8, marker="arr-teal")

    s.save("05_linux_host_shim.svg")


if __name__ == "__main__":
    fig_01_smmu_va_translation()
    fig_02_arena_and_swap()
    fig_03_os_monitor_dual_root()
    fig_04_guest_mailbox_rpc()
    fig_05_linux_host_shim()
    print(f"Generated 5 SVG figures in {OUT}")
