#!/usr/bin/env python3
"""make-figures.py -- draw the documentation figures as SVG files.

Run by docs/build-pdf.sh before pandoc (or on its own, from any folder).
Writes docs/figures/*.svg: memory maps, the virtual-address bit split, the
SD card layout and the slot layouts are drawn here; the two flow charts
are Graphviz files (*.dot) rendered with `dot -Tsvg`. No Python package is
needed beyond the standard library.
"""
import pathlib
import subprocess

HERE = pathlib.Path(__file__).resolve().parent
FONT = "DejaVu Sans, Helvetica, Arial, sans-serif"
MONO = "DejaVu Sans Mono, Menlo, monospace"

# Colours by kind: fill, stroke, dashed.
KIND = {
    "os":      ("#dbe9f6", "#4a78a8", False),  # the OS (kernel data, stacks, heap)
    "app":     ("#dff0d8", "#4f8a3c", False),  # apps: slots, code, globals
    "vm":      ("#fbe5cc", "#c07a24", False),  # the TLB / VRAM machinery, swap
    "guest":   ("#e8dff5", "#7a5aa8", False),  # Core 1 supervisors, mailbox
    "store":   ("#f6dede", "#a84a4a", False),  # flash store, SD card
    "free":    ("#f4f4f4", "#9a9a9a", True),   # free / unused
    "planned": ("#fff6c8", "#b39400", True),   # planned by the design
}


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


class Svg:
    def __init__(self, w, h):
        self.w, self.h, self.items = w, h, []

    def rect(self, x, y, w, h, kind="os", rx=4, fill=None, stroke=None, dash=None, sw=1.2):
        f, s, d = KIND[kind]
        f, s = fill or f, stroke or s
        d = d if dash is None else dash
        da = ' stroke-dasharray="5 3"' if d else ""
        self.items.append(
            f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" rx="{rx}" '
            f'fill="{f}" stroke="{s}" stroke-width="{sw}"{da}/>')

    def text(self, x, y, s, size=12, anchor="middle", weight="normal", fill="#222", mono=False, italic=False):
        fam = MONO if mono else FONT
        st = ' font-style="italic"' if italic else ""
        self.items.append(
            f'<text x="{x:.1f}" y="{y:.1f}" font-family="{fam}" font-size="{size}" '
            f'text-anchor="{anchor}" font-weight="{weight}" fill="{fill}"{st}>{esc(s)}</text>')

    def lines(self, x, y, lst, size=12, anchor="middle", first_bold=True, gap=1.25, fill="#222"):
        """Text lines centred vertically on y."""
        n = len(lst)
        y0 = y - (n - 1) * size * gap / 2 + size * 0.35
        for i, s in enumerate(lst):
            self.text(x, y0 + i * size * gap, s, size, anchor,
                      "bold" if (first_bold and i == 0) else "normal", fill)

    def line(self, x1, y1, x2, y2, stroke="#666", sw=1, dash=False, arrow=False):
        da = ' stroke-dasharray="4 3"' if dash else ""
        ar = ' marker-end="url(#arr)"' if arrow else ""
        self.items.append(f'<line x1="{x1:.1f}" y1="{y1:.1f}" x2="{x2:.1f}" y2="{y2:.1f}" '
                          f'stroke="{stroke}" stroke-width="{sw}"{da}{ar}/>')

    def path(self, d, stroke="#666", sw=1, fill="none", arrow=False, dash=False):
        ar = ' marker-end="url(#arr)"' if arrow else ""
        da = ' stroke-dasharray="4 3"' if dash else ""
        self.items.append(f'<path d="{d}" stroke="{stroke}" stroke-width="{sw}" fill="{fill}"{ar}{da}/>')

    def save(self, name):
        head = (f'<svg xmlns="http://www.w3.org/2000/svg" width="{self.w}" height="{self.h}" '
                f'viewBox="0 0 {self.w} {self.h}">\n'
                '<defs><marker id="arr" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" '
                'markerHeight="7" orient="auto-start-reverse"><path d="M0,0 L10,5 L0,10 z" '
                'fill="#666"/></marker></defs>\n'
                f'<rect width="{self.w}" height="{self.h}" fill="white"/>\n')
        (HERE / f"{name}.svg").write_text(head + "\n".join(self.items) + "\n</svg>\n")


def legend(svg, x, y, kinds):
    names = {"os": "OS", "app": "apps", "vm": "virtual memory / swap", "guest": "Core 1 guests",
             "store": "store", "free": "free", "planned": "planned"}
    for k in kinds:
        svg.rect(x, y - 10, 14, 12, k, rx=2)
        svg.text(x + 19, y, names[k], 11, "start")
        x += 26 + 6.6 * len(names[k])


def column(svg, x, y, w, title, regions, end_addr, addr_w=88):
    """A memory map column: regions = [(addr, height, kind, [lines])], top to bottom."""
    svg.text(x + w / 2, y - 12, title, 13, weight="bold")
    yy = y
    for addr, h, kind, lst in regions:
        svg.rect(x, yy, w, h, kind, rx=0)
        if addr:
            svg.text(x - 6, yy + 4, addr, 10.5, "end", mono=True, fill="#444")
            svg.line(x - 4, yy, x, yy, "#888")
        size = 11.5 if h >= 34 else 10.5
        if h < 22 and len(lst) > 1:
            lst = [lst[0] + "  " + "  ".join(lst[1:])]
        svg.lines(x + w / 2, yy + h / 2, lst, size)
        yy += h
    svg.text(x - 6, yy + 4, end_addr, 10.5, "end", mono=True, fill="#444")
    svg.line(x - 4, yy, x, yy, "#888")
    return yy


# ---------------------------------------------------------------- memory maps
def mem_sram():
    s = Svg(820, 720)
    s.text(410, 24, "SRAM (520 KB at 0x20000000; lower 512 KB used, top 8 KB untouched): OS data, supervisors, arena", 13, weight="bold")
    arm = [
        ("0x20000000", 30, "os", [".data + hot MMU + flash writer + pad: 28 KB"]),
        ("0x20007000", 200, "vm", ["SRAM arena s_sram: 384 KB (96 x 4 KB) at 512 KB arena",
                                   "TLB frames (min 64 KB / 16 frames) + process pool",
                                   "(up to 324 KB ARM): blocks for globals,",
                                   "heap, main stack, 2nd-thread stack, rx/tx"]),
        ("0x20068000", 40, "os", ["other .bss + s_procs[16] pointers",
                                  "pool-allocated descriptors, tlb_g"]),
        ("0x20071630", 34, "os", ["µOS++ heap 32 KB (.heap)"]),
        ("0x20079630", 26, "os", ["boot stack 8 KB (.stack)"]),
        ("0x2007B630", 20, "free", ["spare 2,512 B"]),
        ("0x2007C000", 34, "guest", ["rv_sup 8 KB (uses 5,796 B)"]),
        ("0x2007F000", 30, "guest", ["mailbox 1 KB + guest stack 3 KB"]),
    ]
    rv = [
        ("0x20000000", 40, "os", [".psram_ram + .data/hot MMU + pad"]),
        ("0x20007000", 30, "os", ["other .bss + s_procs[16] pointers",
                                  "pool descriptors, tables/stacks"]),
        ("0x2000C000", 190, "vm", ["SRAM arena s_sram: 340 KB (85 x 4 KB) at 512 KB arena",
                                   "TLB frames (min 64 KB / 16 frames) + process pool",
                                   "(up to 280 KB RISC-V): blocks for globals,",
                                   "heap, main stack, 2nd-thread stack, rx/tx"]),
        ("0x20062000", 30, "os", ["rest of .bss + tlb_g, buffers"]),
        ("0x20068D30", 34, "os", ["irq stack 8 KB + boot stack 8 KB"]),
        ("0x2006CD30", 60, "os", ["µOS++ heap 53,968 B (to 0x2007A000)"]),
        ("0x2007A000", 70, "guest", ["arm_sup 20 KB (uses 19,144 B),", "mailbox 1 KB + 3 KB stack"]),
    ]
    column(s, 120, 70, 270, "ARM root", arm, "0x20080000")
    column(s, 530, 70, 270, "RISC-V root", rv, "0x20080000")
    s.text(410, 655, "The OS's code runs from flash; TLB frames and the process pool share one SRAM arena "
           "(dynamic OS-decided admission, MAX_PROC_SLOTS = 16).", 11, fill="#555")
    s.text(410, 672, "With code_arena_kb > 0, 4 KB of the arena is the SRAM s_code_stage buffer "
           "(384/340 KB at 512 KB; arena off keeps 388/344 KB).", 11, fill="#555")
    legend(s, 150, 704, ["os", "app", "vm", "guest", "free"])
    s.save("mem-sram")


def mem_psram():
    s = Svg(820, 600)
    s.text(410, 24, "PSRAM (8 MB): 0x11000000 cached, 0x15000000 uncached (offsets below)", 14, weight="bold")
    arm = [
        ("0 KB", 50, "vm", ["L2 page tables 512 KB", "256 x 2 KB: the 256 MB window"]),
        ("512 KB", 50, "app", ["app area 512 KB (cached): 256 KB", "fallback/temp code, 256 KB Cache Data"]),
        ("1 MB", 50, "app", ["library data windows (cached)", "8 x 64 KB runtime pool, 512 KB"]),
        ("1.5 MB", 60, "app", ["apps' heap area 1 MB (cached)", "heaps grow here when the", "SRAM pool is full"]),
        ("2.5 MB", 200, "vm", ["swap tier 5.5 MB nominal (uncached, DMA)", "1,400 usable slots after 32 KB bitmap",
                               "evicted from the SRAM frames,", "before the SD card"]),
    ]
    rv = [
        ("0 KB", 50, "vm", ["L2 page tables 512 KB"]),
        ("512 KB", 50, "app", ["app area 512 KB (cached)", "the same split"]),
        ("1 MB", 50, "app", ["library data windows (cached)", "8 x 64 KB runtime pool, 512 KB"]),
        ("1.5 MB", 260, "vm", ["swap tier 6.5 MB nominal (uncached, DMA)", "1,656 usable slots",
                               "(no PSRAM heap area: RISC-V", "heaps stay in the SRAM pool)"]),
    ]
    column(s, 110, 70, 270, "ARM root", arm, "8 MB")
    column(s, 520, 70, 270, "RISC-V root", rv, "8 MB")
    s.text(410, 530, "os_config.json: lib_area_kb and psram_heap_kb; the swap starts after them "
           "(libtlb_smmu: TLB_PSRAM_SWAP_OFF).", 11, fill="#555")
    s.text(410, 547, "A non-zero code_arena_kb inserts the executable arena plus its metadata here and "
           "reduces swap (active staging is SRAM s_code_stage).", 11, fill="#555")
    legend(s, 250, 580, ["app", "vm"])
    s.save("mem-psram")


def mem_flash():
    s = Svg(820, 560)
    s.text(410, 24, "Flash (16 MB at 0x10000000, executed in place through the 16 KB XIP cache)", 14, weight="bold")
    flash = [
        ("0x10000000", 60, "os", ["kernel image (OpenOCD)", "~2.11 MB ARM / ~2.18 MB RISC-V (--all)"]),
        ("", 90, "free", ["free: room for the", "kernel to grow (~1.8 MB)"]),
        ("0x10400000", 290, "store", ["app store 12 MB", "(steps 3-5: code cache, data files)"]),
    ]
    column(s, 120, 70, 250, "flash", flash, "0x11000000")
    # zoom of the store
    zx, zy, zw = 560, 130, 230
    store = [
        ("0x10400000", 34, "store", ["directory, copy A 16 KB"]),
        ("0x10404000", 34, "store", ["directory, copy B 16 KB"]),
        ("0x10408000", 56, "app", ["FK_APP app code cache: extent per app", "header, code, globals image"]),
        ("", 56, "app", ["FK_LIBUNIT per slot / FK_LIBSHARE global", "fixed-VA library code + data template"]),
        ("", 50, "store", ["FK_LIBFILE copies + FK_DATA data files", "XIP pointer or VRAM view"]),
        ("", 60, "free", ["free 4 KB sectors"]),
    ]
    column(s, zx, zy, zw, "the app store, in detail", store, "0x10FFFFFF")
    s.path(f"M370,220 L{zx},{zy}", dash=True)
    s.path(f"M370,510 L{zx},{zy + 290}", dash=True)
    s.text(675, 470, "256 entries of 64 B; each change writes", 10.5, fill="#555")
    s.text(675, 485, "the other copy, its superblock last", 10.5, fill="#555")
    legend(s, 180, 540, ["os", "app", "store", "free"])
    s.save("mem-flash")


def mem_vram():
    s = Svg(820, 420)
    s.text(410, 24, "VRAM (the 256 MB window at 0x60000000: trapped, per ASID)", 14, weight="bold")
    vram = [
        ("0x60000000", 180, "vm", ["private to each process (its ASID): 240 MB auto",
                                   "mmap, sys_vmalloc, .vram_bss, flash data files"]),
        ("0x6F000000", 50, "vm", ["fixed-VA library data: 15 MB (0x6F000000-0x6FEFFFFF)",
                                  "__unix_sys page @0x6F000000; .unix_share CoW data @0x6F001000+"]),
        ("0x6FF00000", 50, "vm", ["shared memory 1 MB (shm_open)", "all apps, ASID 0"]),
    ]
    column(s, 130, 70, 290, "virtual addresses", vram, "0x70000000")
    # backing chain
    bx = 540
    s.text(bx + 110, 82, "where a page lives", 13, weight="bold")
    boxes = [("vm", ["SRAM frames", "64-384 KB (16-96; 388/97 arena off)"]), ("vm", ["PSRAM swap tier", "5.0 / 6.0 MB at 512 KB arena, DMA ~71-89 µs"]),
             ("store", ["SD card partition 2", "1 GB, ~1-2 ms a page"])]
    y = 100
    for i, (k, l) in enumerate(boxes):
        s.rect(bx, y, 220, 50, k)
        s.lines(bx + 110, y + 25, l, 11.5)
        if i < 2:
            s.line(bx + 110, y + 50, bx + 110, y + 78, arrow=True)
            s.text(bx + 118, y + 68, "evict" if i == 0 else "spill", 10.5, "start", fill="#555")
        y += 80
    s.path(f"M420,190 C470,190 490,125 {bx},125", arrow=True)
    s.text(410, 382, "Each access to a VRAM address traps (~2 µs on a TLB hit). Code never runs from VRAM.",
           11, fill="#555")
    legend(s, 300, 405, ["vm", "store"])
    s.save("mem-vram")


# ------------------------------------------------------------------ others
def va_bits():
    s = Svg(820, 300)
    s.text(410, 24, "32-bit virtual address: example va = 0x60205028", 14, weight="bold")
    x0, y0, total = 60, 50, 700
    fields = [("[31:28]", 4, "0x6", "window", "256 MB", "free"),
              ("[27:20]", 8, "0x02", "L1 index", "0..255, 1 MB each", "os"),
              ("[19:12]", 8, "0x05", "L2 index", "0..255, 4 KB each", "app"),
              ("[11:0]", 12, "0x028", "page offset", "0..4095 bytes", "vm")]
    x = x0
    for bits, n, val, name, rng, kind in fields:
        w = total * n / 32
        s.text(x + w / 2, y0 + 10, bits, 11, mono=True, fill="#444")
        s.rect(x, y0 + 18, w, 56, kind, rx=0)
        s.text(x + w / 2, y0 + 42, val, 15, weight="bold", mono=True)
        s.text(x + w / 2, y0 + 62, name, 11.5)
        s.text(x + w / 2, y0 + 92, rng, 10.5, fill="#555")
        x += w
    # VPN brace under L1 + L2
    a = x0 + total * 4 / 32
    b = x0 + total * 20 / 32
    yb = y0 + 104
    s.path(f"M{a},{yb} Q{a},{yb + 10} {a + 10},{yb + 10} L{(a + b) / 2 - 10},{yb + 10} "
           f"Q{(a + b) / 2},{yb + 10} {(a + b) / 2},{yb + 20} Q{(a + b) / 2},{yb + 10} "
           f"{(a + b) / 2 + 10},{yb + 10} L{b - 10},{yb + 10} Q{b},{yb + 10} {b},{yb}", stroke="#444")
    s.text(410, yb + 38, "VPN = (va - 0x60000000) >> 12   (16 bits: 0..65535)   example: 0x0205 (page 517)",
           11.5, mono=True)
    s.rect(160, yb + 56, 500, 50, "free", rx=4, dash=False)
    s.text(410, yb + 76, "0x60000000 - 0x6FEFFFFF: private (240 MB auto + 15 MB fixed-VA libs)", 11.5, mono=True)
    s.text(410, yb + 95, "0x6FF00000 - 0x6FFFFFFF: global shared memory (ASID 0)", 11.5, mono=True)
    s.save("va-bits")


def sd_layout():
    s = Svg(820, 330)
    s.text(410, 24, "microSD card: 2-partition MBR, aligned to 4 MiB", 14, weight="bold")
    y = 50
    parts = [(60, 80, "store", ["MBR", "LBA 0, 512 B"]),
             (140, 330, "app", ["partition 1: FAT32 (type 0x0C)", "from LBA 8192 (4 MiB)",
                                "seeded .ELF apps, user files"]),
             (470, 290, "vm", ["partition 2: raw swap (type 0x82)", "1,024 MiB", "found at boot"])]
    for x, w, k, l in parts:
        s.rect(x, y, w, 70, k, rx=0)
        s.lines(x + w / 2, y + 35, l, 11.5)
    s.text(410, 160, "One 32 KB swap bitmap: 262,144 slots of 4 KB = 1,024 MiB", 12.5, weight="bold")
    y2 = 180
    s.rect(60, y2, 170, 56, "vm")
    s.lines(145, y2 + 28, ["slots 0 .. 1,399", "PSRAM 5.5 MiB nominal (0x15280000)"], 11)
    s.rect(240, y2, 520, 56, "store")
    s.lines(500, y2 + 28, ["slots 1,400 .. 262,143", "SD partition 2: 1,018.5 MB, the cold spill"], 11)
    s.line(740, 120, 740, 178, arrow=True, dash=True)
    s.text(410, 268, "SD slot: soff = (slot - 1400) * 4096;   LBA = part2_lba + (soff >> 9)   (8 sectors a page)",
           11.5, mono=True)
    s.text(410, 292, "ARM root shown; the RISC-V root's PSRAM tier is 6.5 MiB nominal, 1,656 usable slots (0x15180000), SD from 1,656.  "
           "PSRAM: DMA CH0 at 125 MHz; SD: SPI1 at 42 MHz (or PIO SDIO)", 10, fill="#555")
    legend(s, 250, 318, ["app", "vm", "store"])
    s.save("sd-layout")


def slot_layout():
    s = Svg(820, 330)
    s.text(410, 24, "Where an app lives (one process)", 14, weight="bold")
    # with PSRAM
    s.text(40, 62, "With PSRAM (the usual case)", 12.5, "start", "bold")
    y = 74
    s.rect(40, y, 230, 54, "app")
    s.lines(155, y + 27, ["Flash code extent (XIP)", ".text .rodata + sorted exidx", "streamed from FAT; fallback PSRAM"], 10.5)
    s.rect(300, y, 90, 54, "app", fill="#cfe6c4")
    s.lines(345, y + 27, ["globals", ".data .bss"], 10.5)
    s.rect(390, y, 150, 54, "app", fill="#eef7ea")
    s.lines(465, y + 27, ["heap  ->", "8 KB (ARM apps)"], 10.5)
    s.rect(550, y, 140, 54, "os")
    s.lines(620, y + 27, ["main stack", "16 KB"], 10.5)
    s.rect(710, y, 70, 54, "os")
    s.lines(745, y + 27, ["2nd stack", "4 KB"], 10.5)
    s.text(495, y + 72, "one block of the SRAM pool (sizes: UNIX_APP_NEEDS or the defaults)", 10.5, fill="#555")
    s.path(f"M300,{y + 62} L690,{y + 62}", stroke="#888")
    s.text(155, y + 72, "code: one flash extent per app (cached)", 10.5, fill="#555")
    s.text(745, y + 72, "own block", 10.5, fill="#555")
    s.text(410, y + 94, "cached code streams from FAT to flash; fallback loads code in the 256 KB PSRAM part/temp workspace",
           10.5, fill="#555", italic=True)
    # without PSRAM
    y = 210
    s.text(40, y - 12, "Without PSRAM", 12.5, "start", "bold")
    s.rect(40, y, 330, 54, "app")
    s.lines(205, y + 27, ["everything the loader places", ".text .rodata .data .bss .init/.fini, exidx"], 10.5)
    s.rect(370, y, 170, 54, "app", fill="#eef7ea")
    s.lines(455, y + 27, ["heap  ->", "8 KB (ARM apps)"], 10.5)
    s.rect(550, y, 140, 54, "os")
    s.lines(620, y + 27, ["main stack", "16 KB"], 10.5)
    s.rect(710, y, 70, 54, "os")
    s.lines(745, y + 27, ["2nd stack", "4 KB"], 10.5)
    s.path(f"M40,{y + 62} L690,{y + 62}", stroke="#888")
    s.text(365, y + 76, "one block of the SRAM pool", 10.5, fill="#555")
    s.path(f"M40,{y + 88} L780,{y + 88}", stroke="#a84a4a", dash=True)
    s.text(410, y + 102, "the file is read into the pool's largest free block at exec, then dropped: the block shrinks", 10.5,
           fill="#a84a4a", italic=True)
    s.save("slot-layout")


def pool_block():
    s = Svg(820, 120)
    s.text(410, 22, "Step 2: one contiguous block of the SRAM pool per process, sized from its needs", 13, weight="bold")
    y = 40
    s.rect(40, y, 330, 50, "app", fill="#cfe6c4")
    s.lines(205, y + 25, [".data .bss", "(+ the code, without PSRAM)"], 11)
    s.rect(370, y, 230, 50, "app", fill="#eef7ea")
    s.lines(485, y + 25, ["heap", "(UNIX_APP_NEEDS .heap)"], 11)
    s.rect(600, y, 180, 50, "os")
    s.lines(690, y + 25, ["main stack", "(UNIX_APP_NEEDS .stack)"], 11)
    s.text(410, 108, "The second thread's stack is taken from the pool when the app creates it.", 10.5, fill="#555")
    s.save("pool-block")


def dot_figures():
    for f in sorted(HERE.glob("*.dot")):
        subprocess.run(["dot", "-Tsvg", str(f), "-o", str(f.with_suffix(".svg"))], check=True)


if __name__ == "__main__":
    mem_sram()
    mem_psram()
    mem_flash()
    mem_vram()
    va_bits()
    sd_layout()
    slot_layout()
    pool_block()
    dot_figures()
    print("figures:", " ".join(sorted(p.name for p in HERE.glob("*.svg"))))
