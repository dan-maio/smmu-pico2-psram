---
title: "Big code and big data, in plain English"
subtitle: "Code and libraries run from flash; data goes to VMEM; the bigcpp test and its benchmarks"
date: "22 December 2026"
---

# Big code and big data, in plain English

## The rule

| What | Where it is kept | Where it runs / lives while used |
|---|---|---|
| App files (`.elf`) and libraries (`.lib`) | the SD card | **flash** (the 12 MB app store), run in place (XIP) |
| Big data | | **VMEM**: a 256 MB window per process, paged in SRAM frames, swapped to PSRAM, then to the SD card |
| Small data (globals, heap, stack) | | PSRAM (globals of an app in flash) and the SRAM pool (heap, stack) |

Code never runs from SRAM or PSRAM. There is no code paging and there are
no overlays: an app's code is in flash whole, or the app does not run.

## What happens at `exec`

1. The OS opens the app file on the SD card and computes its key (size,
   CRC-32, ISA, the OS build).
2. **The app has a copy in flash with that key** (an earlier run made it):
   the OS copies its initial globals into PSRAM, takes a heap and a stack
   from the SRAM pool, and starts it. Nothing is linked; the card is read
   only to check the keys (size, CRC-32) of the app file and of its
   library files.
3. **No copy yet:** the OS reads the app's imports and the symbol tables
   of the `.lib` files on the card (names only), and chooses the libraries
   that define what the app imports (and what those import). Only these are
   copied into the store; the other libraries on the card are not touched.
   It links app and libraries straight into a free part of the flash store
   (no copy of the code in RAM), writes the directory entry last, then
   starts the app as in 2. A shared library is linked into flash once and
   used by every app that imports from it.
4. **The app is already running:** its flash copy is linked for its own
   globals block, so a second instance gets a second copy (2 or 3).
5. **The store is full:** copies that are not running are dropped, oldest
   first, until the new one fits. The SD card always keeps the files, so a
   dropped app or library is simply linked again at its next `exec`.
6. **It still does not fit** (or there is no PSRAM for its globals):
   `exec` refuses it and says why (`exec: cannot run 'x' from flash: ...`).

So the SD card is where code is kept, flash is where it runs, and the flash
store works as a cache of the card: after the first run, an app starts
without linking (the card is read only to check that its files did not
change).

## Big data

An app gets big data from `sys_vmalloc` (or `mmap`). Every load or store in
that window traps; the OS finds the page, brings it into an SRAM frame
(from PSRAM swap or the SD card), and does the access: about 2 µs when
the page is in SRAM. So big data is worked on in **blocks**:
`sys_vread` / `sys_vwrite` copy a block (for example 4 KB) between VMEM and
a buffer in RAM with one page lookup per page, then the app computes on
the buffer at full speed.

## The test: `bigcpp`

`tests/rp2350-unix-mixt/bigcpp/` is a C++ app written like a real one (no
generated code), with three shared C++ libraries. All of it is on the SD
card until `exec`.

| Part | What it does | Uses |
|---|---|---|
| interp | a small interpreter (lexer, parser, a tree of node classes with virtual `eval`, functions, arrays) runs four scripts: `fib (20)`, a prime sieve, a quicksort, the longest Collatz chain; each result is compared with the same computation in C++; two scripts with errors must be caught | the app's own code |
| data | 65,536 records (2 MB) in VMEM, in 4 KB blocks: fill, read back (CRC-32), per-key totals in a hash map against reference totals, an external sort by (key, id): 16 sorted runs in VMEM merged into another VMEM area, then 1,024 sorted pairs checked against their records | VMEM; `bcsha` (CRC-32) |
| text | 256 KB of generated text in VMEM: a word count in a hash map against the generator's counts, LZ compression of every 8 KB chunk, decompression, SHA-256 before and after | VMEM; `bclz`, `bcsha` |
| num | a 1,024-point FFT (impulse, round trip, Parseval) and 20 linear systems of 40 equations (LU) | `bcmath` |

The libraries: `bcsha` (SHA-256 and CRC-32, a class and a table built by a
global constructor), `bclz` (LZ77 with hash chains), `bcmath` (FFT and LU
solver, float). The app's own containers (a growable array, a hash map, a
string, an introsort) are templates. The app returns the number of failed
checks (24 checks) and writes its part times to `BCARM.TXT` / `BCRV.TXT`.

The same sources build for host Linux (`make -C tests/rp2350-unix-mixt/host
test`: the libraries become `.so` files).

The boot self-test (`--all`) runs `bigcpp` natively and as a guest of the
other ISA on Core 1, each one cold (the flash store cleared first, so the
app and its three libraries are read from the SD card and linked into
flash) and then three times cached. The shell command `bench APP [runs]`
does the same for any app.

## Benchmarks

Waveshare RP2350-PiZero, 22 December 2026 (ARM root) and 25 December 2026
(RISC-V root), first boot after flashing.
"cold": the flash store cleared, the app and its libraries linked from the
SD card into flash; "cached": run from the flash copy (best of 3). "run" is
the app's own time; "exec" adds loading.

| Root | App | Cold run | Cold exec | Cached run | Cached exec | Checks |
|---|---|---|---|---|---|---|
| ARM | `bigcpp-arm.elf` (native) | 2.55 s | 7.19 s | 2.56 s | 2.64 s | 24 / 0 |
| ARM | `bigcpp-riscv.elf` (guest, Core 1) | 5.46 s | 11.99 s | 5.44 s | 5.58 s | 24 / 0 |
| RISC-V | `bigcpp-riscv.elf` (native) | 4.48 s | 11.34 s | 4.48 s | 4.61 s | 24 / 0 |
| RISC-V | `bigcpp-arm.elf` (guest, Core 1) | 4.23 s | 9.17 s | 4.23 s | 4.31 s | 24 / 0 |

The app's parts, in millions of cycles (250 MHz):

| Instance | Interpreter | VMEM data | Text | Numbers (FFT, LU) | All |
|---|---|---|---|---|---|
| ARM native | 193 | 296 | 111 | 12 | 614 |
| RISC-V guest on the ARM root | 344 | 374 | 175 | 405 | 1,300 |
| RISC-V native | 199 | 483 | 136 | 294 | 1,112 |
| ARM guest on the RISC-V root | 566 | 346 | 120 | 13 | 1,045 |

What the numbers say:

- A cached exec costs about 0.1 s more than the run: the app starts from
  its flash copy at once.
- A cold exec adds 4.6 to 6.6 s: reading the app and its three libraries
  from the card, linking them and writing them to flash. Only the
  libraries the app uses are read and copied (chosen from the symbol
  tables on the card); copying every library on the card took 29 s.
- Running from flash costs nothing visible: the cached run is within 2 %
  of the first run.
- The RISC-V core has no FPU: its number part takes about 23 to 35 times as
  long.
- Every access to the window goes through a trap. On the RISC-V root the
  kernel's trap entry runs from SRAM, as `libtlb_smmu` does: from flash it
  shared the 16 KB XIP cache with the app's code, and the time of the native
  app was between 1,450 and 3,900 million cycles, by where the linker had
  put it.
- The VMEM part (2 MB of records, in 4 KB blocks) is the biggest part on
  two of the four instances (on the RISC-V guest the soft-float number
  part is bigger, on the ARM guest the interpreter): it runs at memory speed once the pages are in.

## Limits

- An app (with its libraries) must fit the flash store (12 MB, less what
  other running apps use).
- A cached app's globals sit in a fixed 256 KB PSRAM area (`Cache Data`),
  shared by every copy in flash.
- Writing a copy to flash costs time once (sector erases and page
  programs); the store's sectors endure about 100,000 erases each.
