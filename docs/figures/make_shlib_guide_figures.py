#!/usr/bin/env python3
"""Generate clean vector SVG diagrams for docs/shared_libraries_explained.md.

Uses only the Python standard library. Writes SVGs to docs/figures/shlib_guide/.
Color palette matches docs/pdf-style.typ for cohesive PDF rendering.
"""
import pathlib

OUT = pathlib.Path(__file__).resolve().parent / "shlib_guide"
OUT.mkdir(parents=True, exist_ok=True)

FONT = "Noto Sans, DejaVu Sans, Helvetica, Arial, sans-serif"
MONO = "Noto Sans Mono, DejaVu Sans Mono, Menlo, monospace"

# Harmonized palette matching docs/pdf-style.typ
PAL = {
    "ink":      "#12263A",
    "muted":    "#5A6B7B",
    "border":   "#CBD6E2",
    "bg":       "#FFFFFF",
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
    def __init__(self, w: int, h: int, title: str = ""):
        self.w = w
        self.h = h
        self.title = title
        self.items = []

    def add(self, raw: str):
        self.items.append(raw)

    def box(
        self,
        x: float,
        y: float,
        w: float,
        h: float,
        fill: str = "#FFFFFF",
        stroke: str = "#CBD6E2",
        rx: float = 6,
        sw: float = 1.4,
        dash: str = "",
    ):
        da = f' stroke-dasharray="{dash}"' if dash else ""
        self.add(
            f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" '
            f'rx="{rx}" fill="{fill}" stroke="{stroke}" stroke-width="{sw}"{da}/>'
        )

    def header_box(
        self,
        x: float,
        y: float,
        w: float,
        h: float,
        hdr_h: float,
        title: str,
        fill: str,
        stroke: str,
        hdr_fill: str,
        hdr_text: str = "#FFFFFF",
        rx: float = 6,
        title_size: float = 11.5,
    ):
        self.box(x, y, w, h, fill=fill, stroke=stroke, rx=rx, sw=1.5)
        # Header band with rounded top corners only
        r = rx
        d = (
            f"M {x+r:.1f},{y:.1f} H {x+w-r:.1f} Q {x+w:.1f},{y:.1f} {x+w:.1f},{y+r:.1f} "
            f"V {y+hdr_h:.1f} H {x:.1f} V {y+r:.1f} Q {x:.1f},{y:.1f} {x+r:.1f},{y:.1f} Z"
        )
        self.add(f'<path d="{d}" fill="{hdr_fill}"/>')
        self.text(
            x + w / 2,
            y + hdr_h / 2 + 4,
            title,
            size=title_size,
            weight="bold",
            fill=hdr_text,
        )

    def pill(
        self,
        x: float,
        y: float,
        w: float,
        h: float,
        label: str,
        fill: str,
        stroke: str,
        text_fill: str = "#12263A",
        size: float = 9.5,
        mono: bool = False,
    ):
        self.box(x, y, w, h, fill=fill, stroke=stroke, rx=h / 2, sw=1.1)
        self.text(
            x + w / 2,
            y + h / 2 + size * 0.35,
            label,
            size=size,
            weight="bold",
            fill=text_fill,
            mono=mono,
        )

    def text(
        self,
        x: float,
        y: float,
        s: str,
        size: float = 11,
        anchor: str = "middle",
        weight: str = "normal",
        fill: str = PAL["ink"],
        mono: bool = False,
        italic: bool = False,
    ):
        fam = MONO if mono else FONT
        st = ' font-style="italic"' if italic else ""
        self.add(
            f'<text x="{x:.1f}" y="{y:.1f}" font-family="{fam}" font-size="{size}" '
            f'text-anchor="{anchor}" font-weight="{weight}" fill="{fill}"{st}>{esc(s)}</text>'
        )

    def lines(
        self,
        x: float,
        y: float,
        lst,
        size: float = 10.5,
        anchor: str = "middle",
        first_bold: bool = False,
        gap: float = 1.35,
        fill: str = PAL["ink"],
        mono: bool = False,
    ):
        n = len(lst)
        y0 = y - (n - 1) * size * gap / 2 + size * 0.35
        for i, s in enumerate(lst):
            w = "bold" if (first_bold and i == 0) else "normal"
            self.text(x, y0 + i * size * gap, s, size=size, anchor=anchor, weight=w, fill=fill, mono=mono)

    def arrow(
        self,
        x1: float,
        y1: float,
        x2: float,
        y2: float,
        stroke: str = "#3B556E",
        sw: float = 1.6,
        dash: str = "",
        marker: str = "arr",
    ):
        da = f' stroke-dasharray="{dash}"' if dash else ""
        self.add(
            f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}" '
            f'stroke="{stroke}" stroke-width="{sw}"{da} marker-end="url(#{marker})"/>'
        )

    def path(
        self,
        d: str,
        stroke: str = "#3B556E",
        sw: float = 1.6,
        dash: str = "",
        marker: str = "arr",
        fill: str = "none",
    ):
        da = f' stroke-dasharray="{dash}"' if dash else ""
        mk = f' marker-end="url(#{marker})"' if marker else ""
        self.add(
            f'<path d="{d}" fill="{fill}" stroke="{stroke}" stroke-width="{sw}"{da}{mk}/>'
        )

    def save(self, filename: str):
        defs = """<defs>
  <marker id="arr" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
    <path d="M0,1 L9,5 L0,9 z" fill="#3B556E"/>
  </marker>
  <marker id="arr-teal" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
    <path d="M0,1 L9,5 L0,9 z" fill="#0E7C86"/>
  </marker>
  <marker id="arr-amber" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
    <path d="M0,1 L9,5 L0,9 z" fill="#B45309"/>
  </marker>
  <marker id="arr-purple" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
    <path d="M0,1 L9,5 L0,9 z" fill="#6A4C93"/>
  </marker>
  <marker id="arr-green" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
    <path d="M0,1 L9,5 L0,9 z" fill="#2E7D32"/>
  </marker>
  <marker id="arr-red" viewBox="0 0 10 10" refX="8.5" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
    <path d="M0,1 L9,5 L0,9 z" fill="#B03A3A"/>
  </marker>
</defs>"""
        head = (
            f'<svg xmlns="http://www.w3.org/2000/svg" width="{self.w}" height="{self.h}" '
            f'viewBox="0 0 {self.w} {self.h}">\n{defs}\n'
            f'<rect width="{self.w}" height="{self.h}" fill="#FFFFFF"/>\n'
        )
        body = "\n".join(self.items)
        (OUT / filename).write_text(head + body + "\n</svg>\n")


# ---------------------------------------------------------------------------
# Diagram 1: Big Picture End-to-End Pipeline
# ---------------------------------------------------------------------------
def fig_01_big_picture():
    s = Svg(920, 410)
    s.text(460, 26, "End-to-End Lifecycle of a Single-Copy Shared Library (.unix_share / FK_LIBSHARE)", size=14, weight="bold")
    s.text(460, 44, "From raw .lib on microSD to multiple apps executing the exact same Flash code with private per-process data", size=10.5, fill=PAL["muted"])

    # 5 stage cards across the top
    stages = [
        ("1. SD Card (FAT32)", PAL["amber_f"], PAL["amber_s"], PAL["amber_s"],
         ["Unlinked ELF (-r)", "shc-arm.lib", "cb-arm.elf", "shx-arm.elf", "No manifest needed"]),
        ("2. Scan & Copy", PAL["red_f"], PAL["red_s"], PAL["red_s"],
         ["lib_scan hashes", "defined globals;", "copies only needed", ".lib -> Flash", "(FK_LIBFILE)"]),
        ("3. Streamed Link", PAL["teal_f"], PAL["teal_s"], PAL["teal_s"],
         ["unit_get links ONCE:", "Code -> Flash XIP", "Data -> Fixed VA", "0x6F001000+", "(FK_LIBSHARE)"]),
        ("4. Launch & Map", PAL["blue_f"], PAL["blue_s"], PAL["blue_s"],
         ["Each process gets", "own ASID + VMA", "CoW from Flash", "template + own", "__unix_sys page"]),
        ("5. Run Many Apps", PAL["green_f"], PAL["green_s"], PAL["green_s"],
         ["App A & App B fetch", "SAME Flash code;", "writes trap -> CoW", "to private SRAM", "frames (isolated)"]),
    ]

    w, h = 156, 152
    gap = 22
    x0 = 26
    y0 = 64
    for i, (title, fill, stroke, hfill, body) in enumerate(stages):
        x = x0 + i * (w + gap)
        s.header_box(x, y0, w, h, 30, title, fill=fill, stroke=stroke, hdr_fill=hfill, title_size=10.5)
        s.lines(x + w / 2, y0 + 92, body, size=10, gap=1.4)
        if i < len(stages) - 1:
            s.arrow(x + w + 2, y0 + h / 2, x + w + gap - 2, y0 + h / 2, stroke="#3B556E", sw=1.8)

    # Bottom summary band: What runs where & why
    by = 242
    s.box(26, by, 868, 148, fill=PAL["wash"], stroke=PAL["border"], rx=8, sw=1.3)
    s.text(460, by + 22, "Where Each Piece Lives at Runtime (Zero Code Duplication, Full Data Isolation)", size=12, weight="bold")

    cols = [
        ("QSPI Flash XIP (16 MB)", "0x10400000 - 0x10FFFFFF", PAL["teal_f"], PAL["teal_s"],
         ["ONE linked code + .rodata copy", "ONE read-only initial data template", "Streamed export table & .ARM.exidx", "Executed directly at XIP speed (no trap)"]),
        ("Soft-MMU Window (256 MB VA)", "0x6F000000 - 0x6FEFFFFF", PAL["purple_f"], PAL["purple_s"],
         ["0x6F000000: per-process __unix_sys", "0x6F001000+: fixed VA per FK_LIBSHARE", "Same VA in every app -> no PIC/GOT", "Writes break CoW -> private SRAM frame"]),
        ("SRAM Arena + PSRAM + SD Swap", "Physical Backing Tiers", PAL["blue_f"], PAL["blue_s"],
         ["Touched library pages live in 4 KB SRAM", "Dirty pages evict to PSRAM -> SD swap", "Stacks & heaps in SRAM pool (fast)", "Destroyed cleanly at process exit"]),
    ]
    cw = 268
    cgap = 18
    cx0 = 40
    for i, (ct, sub, fill, stroke, lines) in enumerate(cols):
        cx = cx0 + i * (cw + cgap)
        s.box(cx, by + 34, cw, 102, fill=fill, stroke=stroke, rx=6, sw=1.2)
        s.text(cx + cw / 2, by + 51, ct, size=10.5, weight="bold", fill=stroke)
        s.text(cx + cw / 2, by + 65, sub, size=8.8, mono=True, fill=PAL["muted"])
        s.lines(cx + cw / 2, by + 101, lines, size=9.3, gap=1.32)

    s.save("01_big_picture.svg")


# ---------------------------------------------------------------------------
# Diagram 2: SD Card Discovery & Copy to Flash App Store
# ---------------------------------------------------------------------------
def fig_02_sd_to_flash():
    s = Svg(920, 465)
    s.text(460, 26, "Step 1: Symbol-Driven Discovery on microSD and Copying to the Flash App Store", size=14, weight="bold")
    s.text(460, 44, "Only libraries actually needed by the app's unresolved symbols are copied to Flash as FK_LIBFILE extents", size=10.5, fill=PAL["muted"])

    # Left: microSD card FAT32
    s.header_box(24, 64, 236, 376, 32, "microSD Card (FAT32 Partition 1)", fill=PAL["amber_f"], stroke=PAL["amber_s"], hdr_fill=PAL["amber_s"], title_size=11)
    files = [
        ("shx-arm.elf", "App: U shc_sum, shc_bump, shc_addr", PAL["green_f"], PAL["green_s"]),
        ("shc-arm.lib", "Def: shc_* | has .unix_share", PAL["teal_f"], PAL["teal_s"]),
        ("shp-arm.lib", "Def: shp_* | no .unix_share", PAL["blue_f"], PAL["blue_s"]),
        ("libc-arm.lib", "210 KB | unused by shx -> SKIPPED", PAL["gray_f"], PAL["gray_s"]),
        ("alt1 / alt2.lib", "exec -l puts chosen lib first", PAL["gray_f"], PAL["gray_s"]),
    ]
    fy = 110
    for name, desc, f, st in files:
        s.box(38, fy, 208, 52, fill=f, stroke=st, rx=5, sw=1.2)
        s.text(142, fy + 19, name, size=10.5, weight="bold", mono=True, fill=PAL["ink"])
        s.text(142, fy + 38, desc, size=9, fill=PAL["muted"])
        fy += 64

    # Middle: Core 0 exec / lib_scan pipeline
    mx = 296
    mw = 290
    s.header_box(mx, 64, mw, 376, 32, "Core 0 Kernel: lib_scan() & libfile_get()", fill=PAL["wash"], stroke=PAL["blue_s"], hdr_fill=PAL["blue_s"], title_size=11)

    steps = [
        ("A. Inspect App Undefined Symbols", "elf_each_global(app): collect U symbols", "Ignore symbols already in OS / supervisor", PAL["blue_f"], PAL["blue_s"]),
        ("B. Lightweight Card Hash Scan", "lib_card_syms(): reads ONLY .symtab/.strtab", "Stores 32-bit sym_hash[] + .unix_share flag", PAL["purple_f"], PAL["purple_s"]),
        ("C. BFS Closure (max 15 libs)", "Match hash -> copy ONLY matched .lib", "Then scan that .lib's own U imports too", PAL["teal_f"], PAL["teal_s"]),
        ("D. Chunked Copy + CRC32 Verify", "512 B FAT reads -> 4 KB SRAM stage buffer", "Park Core 1 -> flash_write_bytes -> CRC check", PAL["red_f"], PAL["red_s"]),
    ]
    sy = 110
    for i, (t, l1, l2, f, st) in enumerate(steps):
        s.box(mx + 14, sy, mw - 28, 66, fill=f, stroke=st, rx=5, sw=1.2)
        s.text(mx + mw / 2, sy + 18, t, size=10.2, weight="bold", fill=st)
        s.text(mx + mw / 2, sy + 36, l1, size=9.2)
        s.text(mx + mw / 2, sy + 52, l2, size=9.0, fill=PAL["muted"])
        if i < len(steps) - 1:
            s.arrow(mx + mw / 2, sy + 66, mx + mw / 2, sy + 80, stroke="#3B556E", sw=1.5)
        sy += 80

    # Arrows SD -> Kernel
    s.arrow(246, 136, mx + 12, 140, stroke=PAL["green_s"], sw=1.6, marker="arr-green")
    s.arrow(246, 200, mx + 12, 224, stroke=PAL["teal_s"], sw=1.6, marker="arr-teal")
    s.arrow(246, 264, mx + 12, 232, stroke=PAL["blue_s"], sw=1.3, dash="4 3", marker="arr")

    # Right: Flash App Store
    rx = 622
    rw = 274
    s.header_box(rx, 64, rw, 376, 32, "Flash App Store (0x10400000, 12 MB)", fill=PAL["teal_f"], stroke=PAL["teal_s"], hdr_fill=PAL["teal_s"], title_size=11)

    # Dual directory
    s.box(rx + 14, 110, rw - 28, 66, fill="#FFFFFF", stroke=PAL["teal_s"], rx=5, sw=1.2)
    s.text(rx + rw / 2, 128, "Dual Alternating Directory (2 x 16 KB)", size=10, weight="bold", fill=PAL["teal_s"])
    s.text(rx + rw / 2, 144, "256 x 64 B slots (Slot 0 = Superblock + CRCs)", size=9, fill=PAL["ink"])
    s.text(rx + rw / 2, 160, "Written LAST -> power-cut safe", size=9, fill=PAL["muted"])

    # FK_LIBFILE extent
    s.box(rx + 14, 192, rw - 28, 120, fill=PAL["red_f"], stroke=PAL["red_s"], rx=5, sw=1.4)
    s.text(rx + rw / 2, 210, "FK_LIBFILE Extent (shc-arm.lib raw copy)", size=10, weight="bold", fill=PAL["red_s"])
    s.box(rx + 26, 220, rw - 52, 34, fill="#FFFFFF", stroke=PAL["red_s"], rx=3, sw=1)
    s.text(rx + rw / 2, 235, "Sector 0: flash_obj_hdr (4 KB)", size=9.2, weight="bold", mono=True)
    s.text(rx + rw / 2, 248, "name, ISA, file_size, file_crc, kind=4", size=8.5, fill=PAL["muted"])
    s.box(rx + 26, 258, rw - 52, 44, fill="#FFFFFF", stroke=PAL["red_s"], rx=3, sw=1)
    s.text(rx + rw / 2, 276, "Sectors 1..N: Exact raw .lib bytes", size=9.2, weight="bold")
    s.text(rx + rw / 2, 292, "Readable via XIP (zero RAM needed to link!)", size=8.6, fill=PAL["muted"])

    # Freshness check note
    s.box(rx + 14, 326, rw - 28, 98, fill="#FFFFFF", stroke=PAL["border"], rx=5, sw=1.2)
    s.text(rx + rw / 2, 344, "Cache Freshness & Reuse Rules", size=10, weight="bold", fill=PAL["ink"])
    s.lines(rx + rw / 2, 384, [
        "Key = (name, size, CRC32) -- build-independent",
        "Hit: pinned for exec, zero SD copy",
        "Modified on SD: new extent replaces old",
        "Eviction: oldest unpinned FK_LIBFILE goes"
    ], size=9, gap=1.38, fill=PAL["muted"])

    # Arrow Kernel -> Flash
    s.arrow(mx + mw - 12, 382, rx + 12, 260, stroke=PAL["red_s"], sw=1.8, marker="arr-red")
    s.text(603, 305, "XIP", size=9, weight="bold", fill=PAL["red_s"])

    s.save("02_sd_to_flash.svg")


# ---------------------------------------------------------------------------
# Diagram 3: Dependency Graph, Cycles & Three-Way Classification
# ---------------------------------------------------------------------------
def fig_03_classification_graph():
    s = Svg(920, 440)
    s.text(460, 26, "Step 2: Dependency Graph, Cycle Grouping & Three-Way Library Classification", size=14, weight="bold")
    s.text(460, 44, "lib_scan() partitions every discovered library into Per-App, Per-Slot (FK_LIBUNIT), or Single-Copy Global (FK_LIBSHARE)", size=10.5, fill=PAL["muted"])

    # Left Column: Per-App (Callback)
    s.header_box(22, 66, 272, 268, 30, "1. Per-App (Callback into App)", fill=PAL["amber_f"], stroke=PAL["amber_s"], hdr_fill=PAL["amber_s"], title_size=10.8)
    s.box(58, 114, 200, 42, fill=PAL["green_f"], stroke=PAL["green_s"], rx=5)
    s.lines(158, 135, ["cb-arm.elf (App)", "Defines: app_cb(), app_tag"], size=9.5, first_bold=True)
    s.box(58, 188, 200, 46, fill="#FFFFFF", stroke=PAL["amber_s"], rx=5)
    s.lines(158, 211, ["cbk-arm.lib", "Imports app_cb & app_tag from app!"], size=9.5, first_bold=True)
    s.arrow(132, 156, 132, 186, stroke=PAL["green_s"], sw=1.5, marker="arr-green")
    s.arrow(184, 188, 184, 158, stroke=PAL["amber_s"], sw=1.5, marker="arr-amber")
    s.text(104, 174, "calls", size=8.5, fill=PAL["green_s"])
    s.text(218, 174, "imports", size=8.5, fill=PAL["amber_s"])
    s.box(38, 250, 240, 70, fill="#FFFFFF", stroke=PAL["border"], rx=4)
    s.lines(158, 285, [
        "Cannot be shared across apps:",
        "Code embeds cb-arm.elf addresses.",
        "Linked directly inside FK_APP extent."
    ], size=9.2, gap=1.35)

    # Middle Column: Per-Slot Shared (FK_LIBUNIT)
    s.header_box(324, 66, 272, 268, 30, "2. Per-Slot Unit (FK_LIBUNIT)", fill=PAL["blue_f"], stroke=PAL["blue_s"], hdr_fill=PAL["blue_s"], title_size=10.8)
    s.box(340, 112, 110, 34, fill=PAL["green_f"], stroke=PAL["green_s"], rx=5)
    s.text(395, 133, "sa-arm.elf", size=9.8, weight="bold")
    s.box(470, 112, 110, 34, fill=PAL["green_f"], stroke=PAL["green_s"], rx=5)
    s.text(525, 133, "sb-arm.elf", size=9.8, weight="bold")

    s.box(342, 168, 106, 36, fill="#FFFFFF", stroke=PAL["blue_s"], rx=5)
    s.lines(395, 186, ["shq-arm.lib", "(no .unix_share)"], size=8.8, first_bold=True)
    s.box(468, 168, 114, 36, fill="#FFFFFF", stroke=PAL["blue_s"], rx=5)
    s.lines(525, 186, ["shp-arm.lib", "(no .unix_share)"], size=8.8, first_bold=True)

    s.arrow(395, 146, 395, 166, stroke="#3B556E", sw=1.4)
    s.arrow(525, 146, 525, 166, stroke="#3B556E", sw=1.4)
    s.arrow(448, 186, 466, 186, stroke=PAL["blue_s"], sw=1.4)

    # Cycle example inside per-slot
    s.box(340, 218, 240, 38, fill="#FFFFFF", stroke=PAL["blue_s"], rx=5, dash="4 3")
    s.text(460, 234, "Cycles become 1 atomic unit:", size=8.8, weight="bold", fill=PAL["blue_s"])
    s.text(460, 248, "c1 <-> c2 <-> cpp3 linked together", size=8.8, mono=True)

    s.box(340, 266, 240, 56, fill="#FFFFFF", stroke=PAL["border"], rx=4)
    s.lines(460, 294, [
        "1 Flash copy per slot (PSRAM window).",
        "Direct PSRAM globals -> ZERO traps!",
        "Used for libc, shp, shq, hot C++."
    ], size=9.1, gap=1.32)

    # Right Column: Globally Shared Fixed-VA (FK_LIBSHARE)
    s.header_box(626, 66, 272, 268, 30, "3. Single-Copy Global (FK_LIBSHARE)", fill=PAL["teal_f"], stroke=PAL["teal_s"], hdr_fill=PAL["teal_s"], title_size=10.8)
    s.box(642, 112, 74, 32, fill=PAL["green_f"], stroke=PAL["green_s"], rx=5)
    s.text(679, 132, "cb.elf", size=9.5, weight="bold")
    s.box(725, 112, 74, 32, fill=PAL["green_f"], stroke=PAL["green_s"], rx=5)
    s.text(762, 132, "shx.elf", size=9.5, weight="bold")
    s.box(808, 112, 74, 32, fill=PAL["green_f"], stroke=PAL["green_s"], rx=5)
    s.text(845, 132, "sb.elf", size=9.5, weight="bold")

    s.box(656, 174, 212, 54, fill="#FFFFFF", stroke=PAL["teal_s"], rx=6, sw=1.8)
    s.lines(762, 201, [
        "shc-arm.lib  [ .unix_share ]",
        "ONE Flash copy for ALL slots!",
        "Data at fixed VA 0x6F001000"
    ], size=9.4, first_bold=True, gap=1.35)
    s.arrow(679, 144, 718, 172, stroke=PAL["teal_s"], sw=1.5, marker="arr-teal")
    s.arrow(762, 144, 762, 172, stroke=PAL["teal_s"], sw=1.5, marker="arr-teal")
    s.arrow(845, 144, 806, 172, stroke=PAL["teal_s"], sw=1.5, marker="arr-teal")

    s.box(642, 244, 240, 78, fill="#FFFFFF", stroke=PAL["border"], rx=4)
    s.lines(762, 283, [
        "Requirements for FK_LIBSHARE:",
        "1. Every member has .unix_share",
        "2. Zero imports from any app",
        "3. Every imported unit is also fixed-VA"
    ], size=9.1, first_bold=True, gap=1.35)

    # Bottom rule bar: Downgrade propagation
    s.box(22, 352, 876, 70, fill=PAL["wash"], stroke=PAL["border"], rx=6, sw=1.2)
    s.text(460, 372, "Automatic Safety Propagation (Zero Manual Configuration)", size=11, weight="bold", fill=PAL["ink"])
    s.lines(460, 400, [
        "• If a marked .unix_share library imports a per-slot unit (unmarked), lib_scan() automatically downgrades the dependent unit to FK_LIBUNIT.",
        "• Units are topologically sorted (uorder[]): dependencies are linked first so their Flash export tables exist before callers link against them."
    ], size=9.6, gap=1.45)

    s.save("03_classification_graph.svg")


# ---------------------------------------------------------------------------
# Diagram 4: Streamed Linking & Flash Extent Layout
# ---------------------------------------------------------------------------
def fig_04_flash_extent_and_stream():
    s = Svg(920, 495)
    s.text(460, 26, "Step 3: Streamed Linking (SCL Patch 0007) & FK_LIBSHARE Flash Extent Layout", size=14, weight="bold")
    s.text(460, 44, "Code relocates straight into Flash 4 KB at a time — no 256 KB RAM staging buffer required", size=10.5, fill=PAL["muted"])

    # Top flow: Streamed Linking Pipeline
    s.box(24, 62, 872, 152, fill=PAL["wash"], stroke=PAL["border"], rx=8, sw=1.3)
    s.text(460, 82, "unit_get() Streamed Relocation Pipeline (One-Time Build on Cache Miss)", size=11.5, weight="bold")

    pboxes = [
        (40, "1. Measure Pass", PAL["blue_f"], PAL["blue_s"],
         ["measure_split_set_no_init()", "Reads FK_LIBFILE via XIP", "Exact code_b, data_b, exidx", "Allocates share_va & extent"]),
        (256, "2. Stream Code + Reloc", PAL["teal_f"], PAL["teal_s"],
         ["load_split_set_stream_no_init()", "Resolves via link_resolve()", "Streams 4 KB chunks -> sink", "Core 1 parked per sector"]),
        (472, "3. Stream Exports", PAL["purple_f"], PAL["purple_s"],
         ["{hash, addr, name_off} x N", "+ NUL-terminated names", "Streamed to next sector", "Zero full RAM table"]),
        (688, "4. Write Data & Commit", PAL["red_f"], PAL["red_s"],
         ["Write flash_obj_hdr (Sec 0)", "Write page-aligned data tmpl", "Commit alt dir copy LAST", "Power-cut atomic!"]),
    ]
    for i, (bx, bt, bf, bs, bl) in enumerate(pboxes):
        s.header_box(bx, 94, 192, 108, 25, bt, fill=bf, stroke=bs, hdr_fill=bs, title_size=9.8)
        s.lines(bx + 96, 160, bl, size=8.9, gap=1.38)
        if i < len(pboxes) - 1:
            s.arrow(bx + 193, 148, bx + 214, 148, stroke="#3B556E", sw=1.6)

    # Bottom left: FK_LIBSHARE extent anatomy
    s.text(285, 240, "Anatomy of One FK_LIBSHARE Extent in Flash (4 KB Sector-Aligned)", size=11.8, weight="bold")
    ey = 254
    sectors = [
        ("Offset 0x0000", "Sector 0 (4 KB)", "flash_obj_hdr",
         "magic='OBJ1', kind=FK_LIBSHARE(5), share_va=0x6F001000, share_bytes=4096, code_off, exports_off, data_off, libs[] (abs fixed VAs), exidx, CRC",
         PAL["amber_f"], PAL["amber_s"]),
        ("Offset 0x1000", "Code Sectors", "Relocated .text + .rodata + sorted .ARM.exidx",
         "Linked ONCE for this exact Flash XIP address & fixed share_va. Executed directly by ALL apps (ARM/RISC-V). Zero traps.",
         PAL["teal_f"], PAL["teal_s"]),
        ("Sector-aligned", "Export Sectors", "Streamed Export Table",
         "Array of {uint32 hash, uint32 resolved_addr, uint32 name_off} followed by symbol strings. Read directly via XIP by apps linking against this unit.",
         PAL["purple_f"], PAL["purple_s"]),
        ("Sector-aligned", "Template Sectors", "Page-Aligned Read-Only Initial Data Template",
         "Relocated .data + zeroed .bss + .init_array/.fini_array, padded to 4 KB multiple. Never modified in Flash; mapped Copy-on-Write per process.",
         PAL["blue_f"], PAL["blue_s"]),
    ]
    for off, tag, name, desc, f, st in sectors:
        s.box(24, ey, 536, 52, fill=f, stroke=st, rx=5, sw=1.3)
        s.text(34, ey + 18, off, size=8.8, anchor="start", mono=True, fill=PAL["muted"])
        s.text(34, ey + 36, tag, size=8.6, anchor="start", weight="bold", fill=st)
        s.text(136, ey + 18, name, size=10.2, anchor="start", weight="bold", fill=PAL["ink"])
        # wrap desc cleanly in 2 lines
        mid = len(desc) // 2
        sp = desc.find(" ", mid - 12)
        l1, l2 = desc[:sp], desc[sp + 1:]
        s.text(136, ey + 32, l1, size=8.5, anchor="start", fill=PAL["ink"])
        s.text(136, ey + 44, l2, size=8.5, anchor="start", fill=PAL["muted"])
        ey += 58

    # Bottom right: Symbol Resolution Order (link_resolve)
    rx = 584
    rw = 312
    s.header_box(rx, 248, rw, 230, 30, "Symbol Lookup Order (link_resolve)", fill=PAL["wash"], stroke=PAL["ink"], hdr_fill=PAL["ink"], title_size=10.5)
    ranks = [
        ("1", "__unix_sys", "FK_LIBSHARE -> fixed 0x6F000000\nFK_LIBUNIT -> &whdr->sys (PSRAM)", PAL["teal_f"], PAL["teal_s"]),
        ("2", "OS / Guest Supervisor", "libm (native), malloc/free, C++ RT,\nµOS++ API, __errno, __unix_exit", PAL["blue_f"], PAL["blue_s"]),
        ("3", "Shared Units (Flash XIP)", "Search export tables of linked\nFK_LIBSHARE / FK_LIBUNIT deps", PAL["purple_f"], PAL["purple_s"]),
        ("4", "Current Group (App Last)", "Per-app libs, then the app itself\n(SCL patch 0006 ext_first = true)", PAL["green_f"], PAL["green_s"]),
    ]
    ry = 288
    for num, rt, rd, rf, rs in ranks:
        s.box(rx + 12, ry, rw - 24, 42, fill=rf, stroke=rs, rx=5, sw=1.1)
        s.pill(rx + 20, ry + 10, 22, 22, num, fill=rs, stroke=rs, text_fill="#FFFFFF", size=10)
        s.text(rx + 50, ry + 16, rt, size=9.6, anchor="start", weight="bold", fill=PAL["ink"])
        dlines = rd.split("\n")
        s.text(rx + 50, ry + 28, dlines[0], size=8.3, anchor="start", fill=PAL["muted"])
        s.text(rx + 50, ry + 38, dlines[1], size=8.3, anchor="start", fill=PAL["muted"])
        ry += 47

    s.save("04_flash_extent_and_stream.svg")


# ---------------------------------------------------------------------------
# Diagram 5: Centerpiece — Many Apps, ONE Single Library Copy
# ---------------------------------------------------------------------------
def fig_05_single_copy_multi_app():
    s = Svg(920, 578)
    s.text(460, 26, "How Many Apps Execute ONE Single Library Copy Without Corrupting Each Other", size=14.2, weight="bold")
    s.text(460, 44, "Real board scenario: cb-arm.elf (Process A) and shx-arm.elf (Process B) running concurrently on one shc-arm.lib", size=10.5, fill=PAL["muted"])

    # TOP: Single Shared Copy in Flash
    s.header_box(160, 62, 600, 128, 30, "QSPI Flash XIP — ONE SINGLE COPY of shc-arm.lib (FK_LIBSHARE, slot = 0)", fill=PAL["teal_f"], stroke=PAL["teal_s"], hdr_fill=PAL["teal_s"], title_size=11.5)

    # Code half
    s.box(176, 102, 276, 76, fill="#FFFFFF", stroke=PAL["teal_s"], rx=5, sw=1.3)
    s.text(314, 120, "Shared Executable Code (XIP)", size=10.5, weight="bold", fill=PAL["teal_s"])
    s.text(314, 136, "shc_sum() / shc_bump() / shc_addr()", size=9.2, mono=True)
    s.text(314, 152, "Hardcoded load/store to 0x6F001000 (&s_base)", size=8.8, fill=PAL["ink"])
    s.text(314, 167, "Calls API via pointer at 0x6F000000 (__unix_sys)", size=8.6, fill=PAL["muted"])

    # Template half
    s.box(468, 102, 276, 76, fill="#FFFFFF", stroke=PAL["blue_s"], rx=5, sw=1.3)
    s.text(606, 120, "Read-Only Initial Data Template (4 KB)", size=10.5, weight="bold", fill=PAL["blue_s"])
    s.text(606, 138, "s_base = 7   (initial value in Flash)", size=9.5, mono=True, weight="bold", fill=PAL["blue_s"])
    s.text(606, 154, "Never modified! Used as CoW source", size=8.9, fill=PAL["ink"])
    s.text(606, 169, "when any process first touches 0x6F001000", size=8.6, fill=PAL["muted"])

    # MIDDLE: Two concurrent processes
    # Process A (Left)
    s.header_box(24, 248, 412, 164, 30, "Process A: cb-arm.elf  (ASID = 1, Native or Guest)", fill=PAL["green_f"], stroke=PAL["green_s"], hdr_fill=PAL["green_s"], title_size=10.8)
    s.box(38, 288, 180, 112, fill="#FFFFFF", stroke=PAL["green_s"], rx=5)
    s.text(128, 306, "App A Execution", size=9.8, weight="bold", fill=PAL["green_s"])
    s.lines(128, 352, [
        "1. Calls shc_sum(1, 2)",
        "2. CPU jumps to Flash XIP",
        "3. Reads VA 0x6F001000",
        "   -> MPU/PMP Data Trap!",
        "4. Reads s_base == 7"
    ], size=8.9, gap=1.38)

    s.box(228, 288, 194, 112, fill=PAL["purple_f"], stroke=PAL["purple_s"], rx=5)
    s.text(325, 306, "tlb_space_t (ASID 1)", size=9.8, weight="bold", fill=PAL["purple_s"])
    s.box(238, 316, 174, 34, fill="#FFFFFF", stroke=PAL["purple_s"], rx=3)
    s.text(325, 330, "VA 0x6F000000 (ANON)", size=8.6, mono=True, weight="bold")
    s.text(325, 343, "-> Frame F12 (&g_unix_api)", size=8.3, fill=PAL["muted"])
    s.box(238, 358, 174, 34, fill="#FFFFFF", stroke=PAL["purple_s"], rx=3)
    s.text(325, 372, "VA 0x6F001000 (CoW)", size=8.6, mono=True, weight="bold")
    s.text(325, 385, "-> Frame F14 (clean copy)", size=8.3, fill=PAL["muted"])

    # Process B (Right)
    s.header_box(484, 248, 412, 164, 30, "Process B: shx-arm.elf  (ASID = 2, Concurrent!)", fill=PAL["amber_f"], stroke=PAL["amber_s"], hdr_fill=PAL["amber_s"], title_size=10.8)
    s.box(498, 288, 194, 112, fill=PAL["purple_f"], stroke=PAL["purple_s"], rx=5)
    s.text(595, 306, "tlb_space_t (ASID 2)", size=9.8, weight="bold", fill=PAL["purple_s"])
    s.box(508, 316, 174, 34, fill="#FFFFFF", stroke=PAL["purple_s"], rx=3)
    s.text(595, 330, "VA 0x6F000000 (ANON)", size=8.6, mono=True, weight="bold")
    s.text(595, 343, "-> Frame F19 (&g_unix_api)", size=8.3, fill=PAL["muted"])
    s.box(508, 358, 174, 34, fill="#FFFFFF", stroke=PAL["purple_s"], rx=3)
    s.text(595, 372, "VA 0x6F001000 (DIRTY)", size=8.6, mono=True, weight="bold", fill=PAL["amber_s"])
    s.text(595, 385, "-> Frame F21 (CoW broken!)", size=8.3, fill=PAL["amber_s"])

    s.box(702, 288, 180, 112, fill="#FFFFFF", stroke=PAL["amber_s"], rx=5)
    s.text(792, 306, "App B Execution", size=9.8, weight="bold", fill=PAL["amber_s"])
    s.lines(792, 352, [
        "1. Calls shc_bump()",
        "2. CPU jumps to SAME Flash",
        "3. Writes VA 0x6F001000",
        "   -> Trap + CoW Break!",
        "4. s_base becomes 8"
    ], size=8.9, gap=1.38)

    # Arrows: Both apps call SAME Flash code
    s.path("M 128,248 C 128,208 242,216 266,181", stroke=PAL["teal_s"], sw=2.0, marker="arr-teal")
    s.text(122, 214, "Direct XIP Call", size=9, weight="bold", fill=PAL["teal_s"])
    s.path("M 792,248 C 792,202 415,212 362,181", stroke=PAL["teal_s"], sw=2.0, marker="arr-teal")
    s.text(780, 212, "Direct XIP Call (same code!)", size=9, weight="bold", fill=PAL["teal_s"])

    # Dashed CoW template seed arrows (cleanly routed into top of Process A/B)
    s.path("M 560,181 C 560,218 360,216 340,246", stroke=PAL["blue_s"], sw=1.5, dash="5 3", marker="arr")
    s.path("M 642,181 C 642,214 595,218 595,246", stroke=PAL["blue_s"], sw=1.5, dash="5 3", marker="arr")
    s.pill(352, 216, 224, 20, "Lazy CoW memcpy(4 KB) on first fault", fill=PAL["blue_f"], stroke=PAL["blue_s"], text_fill=PAL["blue_s"], size=8.4)

    # BOTTOM: Physical SRAM Frames (Completely Isolated!)
    s.header_box(24, 444, 872, 114, 28, "Physical SRAM Arena (libtlb_smmu 4 KB Page Frames) — Private Physical Storage Per Process", fill=PAL["wash"], stroke=PAL["ink"], hdr_fill=PAL["ink"], title_size=10.8)

    frames = [
        (44, "SRAM Frame F12", "Process A __unix_sys", "0x2000xxxx = &g_unix_api", "Private API ptr (or guest)", PAL["green_f"], PAL["green_s"]),
        (254, "SRAM Frame F14", "Process A shc data", "s_base = 7  (unchanged!)", "Clean CoW copy of Flash", PAL["green_f"], PAL["green_s"]),
        (476, "SRAM Frame F19", "Process B __unix_sys", "0x2000xxxx = &g_unix_api", "Private API ptr (or guest)", PAL["amber_f"], PAL["amber_s"]),
        (686, "SRAM Frame F21", "Process B shc data", "s_base = 8  (private!)", "Dirty ANON -> swaps if evicted", PAL["amber_f"], PAL["amber_s"]),
    ]
    for fx, ft, fs1, fs2, fs3, ff, fst in frames:
        s.box(fx, 482, 190, 66, fill=ff, stroke=fst, rx=5, sw=1.4)
        s.text(fx + 95, 498, ft, size=9.6, weight="bold", fill=fst)
        s.text(fx + 95, 512, fs1, size=8.6, fill=PAL["ink"])
        s.text(fx + 95, 527, fs2, size=9.2, mono=True, weight="bold", fill=PAL["ink"])
        s.text(fx + 95, 541, fs3, size=8.2, fill=PAL["muted"])

    # Arrows from ASIDs to physical frames
    s.arrow(280, 400, 150, 480, stroke=PAL["green_s"], sw=1.6, marker="arr-green")
    s.arrow(350, 400, 349, 480, stroke=PAL["green_s"], sw=1.6, marker="arr-green")
    s.arrow(560, 400, 571, 480, stroke=PAL["amber_s"], sw=1.6, marker="arr-amber")
    s.arrow(630, 400, 781, 480, stroke=PAL["amber_s"], sw=1.6, marker="arr-amber")

    # Isolation badge between Process A & B frames
    s.pill(428, 421, 64, 20, "ISOLATED", fill=PAL["red_s"], stroke=PAL["red_s"], text_fill="#FFFFFF", size=8.3)

    s.save("05_single_copy_multi_app.svg")


# ---------------------------------------------------------------------------
# Diagram 6: Soft-MMU Trap, ASID Soft-TLB & Copy-on-Write Flow
# ---------------------------------------------------------------------------
def fig_06_soft_mmu_trap_cow():
    s = Svg(920, 490)
    s.text(460, 26, "Inside the Soft-MMU: What Happens When Shared Code Touches a Global Variable", size=14, weight="bold")
    s.text(460, 44, "Hardware MPU/PMP traps every 0x6Fxxxxxx data access; libtlb_smmu translates per-ASID and handles Copy-on-Write", size=10.5, fill=PAL["muted"])

    # Row 1: Entry -> Trap -> Soft-TLB check
    s.box(24, 68, 224, 72, fill=PAL["teal_f"], stroke=PAL["teal_s"], rx=6, sw=1.4)
    s.lines(136, 104, [
        "1. Shared XIP Code Executes",
        "ldr / str at VA 0x6F001000",
        "(or Core 1 guest -> RPC mailbox)"
    ], size=9.6, first_bold=True, gap=1.38)

    s.arrow(248, 104, 286, 104, stroke=PAL["teal_s"], sw=1.8, marker="arr-teal")

    s.box(288, 68, 252, 72, fill=PAL["red_f"], stroke=PAL["red_s"], rx=6, sw=1.4)
    s.lines(414, 104, [
        "2. Hardware Data Fault",
        "ARM MPU (AP=00, XN=1) -> MemManage",
        "RISC-V PMP (no R/W/X) -> mcause 5/7"
    ], size=9.4, first_bold=True, gap=1.38)

    s.arrow(540, 104, 578, 104, stroke=PAL["red_s"], sw=1.8, marker="arr-red")

    s.box(580, 68, 316, 72, fill=PAL["purple_f"], stroke=PAL["purple_s"], rx=6, sw=1.4)
    s.lines(738, 104, [
        "3. Soft-TLB Lookup (tlb_touch_l)",
        "32-entry 2-way cache keyed by (ASID, VPN)",
        "Check effective_tlb_prot (WRITE held back if CoW!)"
    ], size=9.3, first_bold=True, gap=1.38)

    # Branch A: Fast Hit (right side down)
    s.arrow(810, 140, 810, 194, stroke=PAL["green_s"], sw=1.8, marker="arr-green")
    s.pill(748, 152, 124, 20, "HIT + PERM OK", fill=PAL["green_f"], stroke=PAL["green_s"], text_fill=PAL["green_s"], size=8.5)

    s.box(696, 196, 200, 118, fill=PAL["green_f"], stroke=PAL["green_s"], rx=6, sw=1.4)
    s.lines(796, 255, [
        "Fast Path (~2.1 µs)",
        "Set ACCESSED / DIRTY",
        "Decode instruction in",
        "tlb_emulate(_rv).c",
        "Read/write physical",
        "SRAM frame & return"
    ], size=9.3, first_bold=True, gap=1.32)

    # Branch B: Miss or CoW Write (left/center down)
    s.path("M 660,140 V 164 H 320 V 194", stroke=PAL["amber_s"], sw=1.8, marker="arr-amber")
    s.pill(382, 154, 188, 20, "TLB MISS or WRITE on CoW", fill=PAL["amber_f"], stroke=PAL["amber_s"], text_fill=PAL["amber_s"], size=8.5)

    # Slow path box container
    s.box(24, 196, 646, 276, fill=PAL["wash"], stroke=PAL["border"], rx=8, sw=1.3)
    s.text(347, 217, "Slow Path Inside tlb_touch_l() — Demand Paging & Copy-on-Write Break", size=11, weight="bold")

    # Step 4: VMA -> Lazy L2/PTE
    s.box(40, 232, 192, 110, fill=PAL["blue_f"], stroke=PAL["blue_s"], rx=5, sw=1.3)
    s.lines(136, 287, [
        "4. Walk Private Space",
        "Find VMA in PSRAM table",
        "First touch? Allocate 2 KB",
        "L2 table & PTE lazily:",
        "TLB_SRC_DIRECT +",
        "TLB_PTE_COW flag"
    ], size=9.0, first_bold=True, gap=1.32)

    s.arrow(232, 287, 258, 287, stroke="#3B556E", sw=1.6)

    # Step 5: Frame Alloc & Fill
    s.box(260, 232, 202, 110, fill=PAL["teal_f"], stroke=PAL["teal_s"], rx=5, sw=1.3)
    s.lines(361, 287, [
        "5. Page-In to 4 KB Frame",
        "frame_alloc_l() from arena",
        "(clock evicts if full -> swap)",
        "SRC_DIRECT: memcpy 4 KB",
        "  from Flash template!",
        "SRC_ANON: memset 0"
    ], size=9.0, first_bold=True, gap=1.32)

    s.arrow(462, 287, 488, 287, stroke="#3B556E", sw=1.6)

    # Step 6: CoW Break on Write
    s.box(490, 232, 166, 110, fill=PAL["amber_f"], stroke=PAL["amber_s"], rx=5, sw=1.3)
    s.lines(573, 287, [
        "6. First Write Break",
        "If write & PTE_COW:",
        "• Clear TLB_PTE_COW",
        "• src -> TLB_SRC_ANON",
        "• Set TLB_PTE_DIRTY",
        "• Refill TLB (R+W)"
    ], size=9.0, first_bold=True, gap=1.32)

    # Arrow from step 6 back to emulate
    s.path("M 656,287 H 694", stroke=PAL["green_s"], sw=1.8, marker="arr-green")

    # Bottom inside slow path: Eviction & Swap life
    s.box(40, 360, 616, 98, fill="#FFFFFF", stroke=PAL["border"], rx=5, sw=1.2)
    s.text(348, 378, "What Happens Under Memory Pressure (Eviction) and at Process Exit", size=10.2, weight="bold", fill=PAL["ink"])
    s.lines(348, 418, [
        "• Clean page (read-only, TLB_SRC_DIRECT): dropped on eviction (zero swap I/O; re-copied from Flash if needed).",
        "• Dirty page (written, TLB_SRC_ANON): evicted to 2-tier swap (PSRAM 5.5/6.5 MiB -> microSD), paged back on reuse.",
        "• Process exit: tlb_space_destroy() frees all private SRAM frames, L1/L2/VMA tables & swap; Flash stays untouched."
    ], size=8.5, gap=1.44)

    # Guest note box bottom right
    s.box(696, 330, 200, 142, fill=PAL["purple_f"], stroke=PAL["purple_s"], rx=6, sw=1.3)
    s.text(796, 350, "Core 1 Guest Path", size=10.2, weight="bold", fill=PAL["purple_s"])
    s.lines(796, 408, [
        "arm_sup / rv_sup catches",
        "0x6Fxxxxxx fault on Core 1,",
        "sends RV_RPC_VMEM_READ",
        "or WRITE via 1 KB mailbox",
        "(0x2007F000) to Core 0,",
        "which runs tlb_touch_l()."
    ], size=8.9, gap=1.34)

    s.save("06_soft_mmu_trap_cow.svg")


# ---------------------------------------------------------------------------
# Diagram 7: Complete 4-Tier Memory Map (Flash, PSRAM, SRAM, VRAM)
# ---------------------------------------------------------------------------
def fig_07_memory_map_complete():
    s = Svg(920, 520)
    s.text(460, 26, "Complete RP2350-UnixMixt Memory Architecture for Shared Libraries", size=14, weight="bold")
    s.text(460, 44, "How Physical Flash, PSRAM, SRAM, and the 256 MB Software-MMU Virtual Window Work Together (ARM Root)", size=10.2, fill=PAL["muted"])

    def draw_col(x, w, title, sub, blocks, end_addr):
        s.text(x + w / 2, 74, title, size=11.5, weight="bold", fill=PAL["ink"])
        s.text(x + w / 2, 88, sub, size=8.8, fill=PAL["muted"])
        yy = 98
        for addr, bh, fill, stroke, lines in blocks:
            s.box(x, yy, w, bh, fill=fill, stroke=stroke, rx=3, sw=1.2)
            s.text(x + 6, yy + 12, addr, size=8.0, anchor="start", mono=True, fill=PAL["muted"])
            s.lines(x + w / 2, yy + bh / 2 + 5, lines, size=8.8, first_bold=True, gap=1.25)
            yy += bh + 3
        s.text(x + w / 2, yy + 10, end_addr, size=8.2, mono=True, fill=PAL["muted"])

    # Column 1: Flash (16 MB)
    draw_col(
        20, 206, "1. QSPI Flash (16 MB)", "XIP Cached @ 0x10000000",
        [
            ("0x10000000", 72, PAL["blue_f"], PAL["blue_s"],
             ["OS Kernel + rv_sup_xip", "~2.4 MB (XIP code/rodata)"]),
            ("0x10400000", 54, PAL["amber_f"], PAL["amber_s"],
             ["App Store Directory", "2 x 16 KB (255 entries)"]),
            ("0x10408000", 224, PAL["teal_f"], PAL["teal_s"],
             ["12 MB App Store Extents", "• FK_LIBFILE (raw .lib)", "• FK_LIBSHARE (1 copy!)", "• FK_LIBUNIT (per-slot)", "• FK_APP (linked apps)", "• FK_DATA (flash put)", "(4 KB erase sectors)"]),
            ("0x10FFF000", 40, PAL["gray_f"], PAL["gray_s"],
             ["Scratch Sector (4 KB)"]),
        ],
        "0x11000000 (16 MB)",
    )

    # Column 2: PSRAM (8 MB)
    draw_col(
        244, 210, "2. PSRAM (8 MB)", "Cached @ 0x11000000",
        [
            ("0x11000000", 52, PAL["purple_f"], PAL["purple_s"],
             ["SMMU Page Tables (512 KB)", "On-demand L1, L2 & VMAs"]),
            ("0x11080000", 72, PAL["green_f"], PAL["green_s"],
             ["App Area (512 KB)", "256 KB stream workspace", "256 KB Cache Data (globals)"]),
            ("0x11100000", 78, PAL["blue_f"], PAL["blue_s"],
             ["Library Windows (512 KB)", "8 x 64 KB runtime bitmap", "lib_hdr_t + FK_LIBUNIT data", "(freed at process exit)"]),
            ("0x11180000", 54, PAL["amber_f"], PAL["amber_s"],
             ["PSRAM Heap (1 MB, ARM)", "Overflow heap regions"]),
            ("0x11280000", 131, PAL["red_f"], PAL["red_s"],
             ["Swap Tier 1 (5.5 / 6.5 MiB)", "1,400 ARM / 1,656 RV slots", "Hot dirty VRAM pages", "(top 32 KB: swap bitmap)"]),
        ],
        "0x11800000 (8 MB)",
    )

    # Column 3: SRAM (520 KB)
    draw_col(
        472, 206, "3. SRAM (520 KB)", "Direct @ 0x20000000",
        [
            ("0x20000000", 54, PAL["blue_f"], PAL["blue_s"],
             ["Kernel .data + Hot Code", "MMU trap + flash writer (28 KB)"]),
            ("0x20007000", 184, PAL["green_f"], PAL["green_s"],
             ["Shared SRAM Arena (388 KB)", "97 x 4 KB unified pages:", "• SMMU Frames (min 64 KB)", "  holds live CoW lib pages", "• Process Pool (up to 324 KB)", "  descriptors, stacks, heaps"]),
            ("0x20068000", 76, PAL["gray_f"], PAL["gray_s"],
             ["OS .bss + µOS++ Heap", "s_procs[16], tlb_g, 32 KB heap", "+ 8 KB boot stack"]),
            ("0x2007C000", 76, PAL["purple_f"], PAL["purple_s"],
             ["Core 1 Guest Reserve", "rv_sup (8 KB) / arm_sup (20 KB)", "1 KB Mailbox @ 0x2007F000", "Guest Stack -> 0x20080000"]),
        ],
        "0x20082000 (520 KB)",
    )

    # Column 4: Soft-MMU VRAM (256 MB Virtual)
    draw_col(
        696, 204, "4. Soft-MMU VRAM (256 MB)", "Virtual @ 0x60000000 (No-Exec)",
        [
            ("0x60000000", 164, PAL["wash"], PAL["border"],
             ["Auto mmap() Space (240 MB)", "Per-ASID private virtual data", "Big arrays, sys_vmalloc,", "sys_flash_mmap files", "(allocator skips 0x6F000000+)"]),
            ("0x6F000000", 60, PAL["teal_f"], PAL["teal_s"],
             ["Fixed __unix_sys Page (4 KB)", "TLB_MAP_ANON | TLB_MAP_LIB", "Patched via tlb_write per proc"]),
            ("0x6F001000", 110, PAL["teal_f"], PAL["teal_s"],
             ["Fixed-VA Shared Lib Window", "15 MB - 4 KB (TLB_MAP_LIB)", "Each FK_LIBSHARE gets unique", "page-aligned share_va range;", "CoW from Flash template"]),
            ("0x6FF00000", 56, PAL["amber_f"], PAL["amber_s"],
             ["Named Global SHM (1 MB)", "16 segments (ASID 0 global)"]),
        ],
        "0x70000000 (256 MB VA)",
    )

    s.save("07_memory_map_complete.svg")


# ---------------------------------------------------------------------------
# Diagram 8: One Source -> RP2350 (.elf/.lib) vs Native Linux (bin/.so)
# ---------------------------------------------------------------------------
def fig_08_host_linux_portability():
    s = Svg(920, 400)
    s.text(460, 25, "One C/C++ Source Tree -> RP2350 Target (.elf / .lib) vs. Native Linux (bin / .so)", size=14, weight="bold")
    s.text(460, 43, "Every app and library compiles unmodified on host Linux using host/unix_host.h and standard gcc/g++ -fPIC -shared", size=10.2, fill=PAL["muted"])

    # Left: Shared portable sources
    s.header_box(24, 74, 212, 296, 30, "Portable C/C++ Sources", fill=PAL["teal_f"], stroke=PAL["teal_s"], hdr_fill=PAL["teal_s"], title_size=10.8)
    s.box(38, 118, 184, 72, fill="#FFFFFF", stroke=PAL["teal_s"], rx=5)
    s.lines(130, 154, [
        "App Sources (shx.c, cb.c,",
        "  sa.cpp, bigcpp, ...)",
        "#ifdef __linux__",
        "  #include \"unix_host.h\"",
        "#else  #include \"unix.h\""
    ], size=8.6, first_bold=True, gap=1.32, mono=False)

    s.box(38, 204, 184, 76, fill="#FFFFFF", stroke=PAL["teal_s"], rx=5)
    s.lines(130, 242, [
        "Library Sources (shc.c,",
        "  shp.cpp, cbk.c, cppsh...)",
        "Same C/C++ API & checks;",
        ".unix_share marker stays",
        "(harmless on Linux!)"
    ], size=8.6, first_bold=True, gap=1.32)

    s.box(38, 294, 184, 62, fill=PAL["wash"], stroke=PAL["border"], rx=5)
    s.lines(130, 325, [
        "Target-only guards:",
        "UNIX_APP_NEEDS(...) -> empty",
        "Address checks -> #ifndef"
    ], size=8.6, first_bold=True, gap=1.32)

    # Top Right Path: RP2350 Board Build
    s.header_box(282, 68, 614, 138, 28, "Path A: RP2350 Target Build (xPack arm-none-eabi / riscv-none-elf)", fill=PAL["blue_f"], stroke=PAL["blue_s"], hdr_fill=PAL["blue_s"], title_size=10.5)
    rp_steps = [
        (296, 186, "1. Cross-Compile (-r)", ["-fno-pic -ffreestanding -r", "-T app_elf.ld (<=64 secs)", "objcopy --localize-symbols"]),
        (498, 186, "2. Artifacts on microSD", ["shx-arm.elf / shc-arm.lib", "shx-riscv.elf / shc-riscv.lib", "Unlinked relocatable ELFs"]),
        (700, 182, "3. Board Execution", ["Flash XIP streamed link", "FK_LIBSHARE @ 0x6F001000", "Soft-MMU CoW per ASID"]),
    ]
    for i, (rx, rw, rt, rl) in enumerate(rp_steps):
        s.box(rx, 106, rw, 88, fill="#FFFFFF", stroke=PAL["blue_s"], rx=5)
        s.text(rx + rw / 2, 124, rt, size=9.4, weight="bold", fill=PAL["blue_s"])
        s.lines(rx + rw / 2, 160, rl, size=8.6, gap=1.38)
        if i < 2:
            s.arrow(rx + rw + 1, 150, rx + rw + 15, 150, stroke=PAL["blue_s"], sw=1.5)

    # Bottom Right Path: Native Linux Host Build
    s.header_box(282, 226, 614, 148, 28, "Path B: Native Linux Build (make -C tests/rp2350-unix-mixt/host test)", fill=PAL["green_f"], stroke=PAL["green_s"], hdr_fill=PAL["green_s"], title_size=10.5)
    lx_steps = [
        (296, 186, "1. Host gcc / g++", ["Libs: -fPIC -shared -> .so", "Apps: -Lbuild/host/lib", "-Wl,-rpath,... (-rdynamic cb)"]),
        (498, 186, "2. Linux Artifacts", ["build/host/bin/shx, cb, sa", "build/host/lib/libshc.so", "Standard ET_DYN + glibc"]),
        (700, 182, "3. Native Execution", ["Linux ld.so + HW MMU", "pthreads, /dev/shm, POSIX", "44/44 host gate in seconds!"]),
    ]
    for i, (rx, rw, rt, rl) in enumerate(lx_steps):
        s.box(rx, 264, rw, 96, fill="#FFFFFF", stroke=PAL["green_s"], rx=5)
        s.text(rx + rw / 2, 282, rt, size=9.4, weight="bold", fill=PAL["green_s"])
        s.lines(rx + rw / 2, 322, rl, size=8.6, gap=1.38)
        if i < 2:
            s.arrow(rx + rw + 1, 312, rx + rw + 15, 312, stroke=PAL["green_s"], sw=1.5, marker="arr-green")

    # Fork arrows from sources -> RP2350 & Linux
    s.path("M 236,165 C 258,165 260,138 280,138", stroke=PAL["blue_s"], sw=1.8, marker="arr")
    s.path("M 236,270 C 258,270 260,300 280,300", stroke=PAL["green_s"], sw=1.8, marker="arr-green")

    s.save("08_host_linux_portability.svg")


if __name__ == "__main__":
    fig_01_big_picture()
    fig_02_sd_to_flash()
    fig_03_classification_graph()
    fig_04_flash_extent_and_stream()
    fig_05_single_copy_multi_app()
    fig_06_soft_mmu_trap_cow()
    fig_07_memory_map_complete()
    fig_08_host_linux_portability()
    print(f"Generated 8 SVG figures in {OUT}")
