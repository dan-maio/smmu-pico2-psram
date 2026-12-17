# Libraries (.lib files)

A library is code that several apps share without each one linking it in.
It is a file on the SD card, `name-arm.lib` or `name-riscv.lib`, next to
the apps. An app uses a library by calling its functions or using
its data: nothing else is declared. This is stage A of "libraries in flash"
(`psram_flash_apps_design.md`): library code still comes from the SD card
on each exec. Stage C will keep it in the flash store.

## What a library is

A library is built like an app (`tests/rp2350-unix-mixt/elf-app.mk`): one
ELF relocatable object (`-r`), with libunix and libgcc linked in, but
without crt0, because it has no `main`.

- Its global symbols are what it **exports**.
- Its undefined symbols are what it **imports**: from the OS, and from other
  libraries.

```make
x-arm.lib: x.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< \
	    $(LIBUNIX)/build-arm/libunix-arm.a $(LIBUNIX)/build-arm/libgcc-app-arm.a -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
```

For RISC-V, use `$(RV_CC) $(RV_FLAGS)` and `libunix-rv.a -lgcc`, and name
the file `x-riscv.lib`.

## Names

Every app and library file is named `name-ISA.ext` (FAT32 long names, at
most 63 characters, any case):

| File | Is |
|---|---|
| `name-arm.elf`, `name-riscv.elf` | an app |
| `name-arm.lib`, `name-riscv.lib` | a library |
| `name-lib1-lib2-arm.elf` | an app that uses `lib1-arm.lib` and `lib2-arm.lib` |

The libraries in an app's name are for people: exec finds an app's
libraries by its undefined symbols, not by its name. A test app lists
every library it loads, including the ones another library pulls in
(`pc-prov-cons-arm.elf`: the app calls cons, cons calls prov).

What runs the app gives it and its libraries, besides `__unix_sys`
(libunix's API table pointer, in every case):

| App | Symbols |
|---|---|
| native, both roots | `sinf`, `cosf`, `logf`, `sqrtf`, `log` (the OS's libm) |
| native, ARM root | also the C++ runtime of `.elf` apps: `malloc`/`free`, `new`/`delete`, `std::nothrow`, exceptions, RTTI, and the µOS++ API (`new_app.md`) |
| ARM guest (RISC-V root) | `arm_sup`'s table (`arm_sup_exports.h`): the C++ runtime, `malloc`/`free`, `std::nothrow` |
| RISC-V guest (ARM root) | nothing more (`rv_sup` has no exports) |

Don't link libm into a library: it needs `errno`, and on RISC-V it makes
the file about 50 KB. A native app's libraries use the OS's math
functions. A guest's can't (they are code of the other ISA), so they get
them from `m-arm.lib` / `m-riscv.lib` (`libs/m`): libm's `sinf`, `cosf`,
`logf`, `sqrtf` and `log` with an `errno` of its own (ARM about 9 KB of
code, RISC-V about 24 KB, soft float). It is found by symbol like any
library; app names don't list it. `m-riscv.lib` (73,684 B) reaches the
card with `--all` or `--app` (libraries up to 256 KB), or with
`shell.sh --push` (up to 164 KB) when the pool has a block that big free. C++ libraries are ARM only,
because a RISC-V app has no C++ runtime.

## What exec does

For native and guest apps (the other ISA, on Core 1), only with PSRAM (the
app area). The libraries are of the app's ISA.

1. **What is missing.** The app's undefined symbols that what runs it
   (table above) doesn't give. If there are none, nothing more is done.
2. **Candidates.** The library files of the app's ISA on the SD root
   (`*-arm.lib` or `*-riscv.lib`), at
   most 24. They are read into the app's app-area gap, below the app file.
   A file that isn't an ELF relocatable object of the ISA, can't be read,
   or doesn't fit in what is left of the gap is skipped, with a message.
3. **Closure.** Each missing symbol is taken from the first candidate that
   exports it. That library's own imports are then looked up the same way,
   until nothing more is found. At most 16 libraries per app. A symbol that
   no library exports is left for the loader, which names it.
4. **Load.** The libraries are loaded as one group, with SCL's
   `reloc::load_split_set_no_init()` (patch 0005). Libraries may import
   each other, cycles included (c1 → c2 → cpp3 → c2 …).
   - Their code goes right after the app's code, in the app's own app-area
     block.
   - Their globals go in the slot's **library window**: `lib_window_base +
     slot × lib_window_kb` (PSRAM, `os_config.json`).
   - Their imports resolve to the group's exports first, then what runs
     the app gives. Their `__unix_sys` is a word in the window's header
     (`lib_hdr_t`, `guest_bridge.h`).
     Their `.ARM.exidx` sections become one sorted table, registered for
     the group's code.
5. **The app** is linked against what runs it first, then the group's
   exports.
6. **The block shrinks** to the app's and the libraries' code. The files
   are dead once loaded.
7. **Constructors and destructors**, in the app's thread (a guest's: run
   by its supervisor on Core 1, `rv_sup` or `arm_sup`, which first writes
   its own API table into the header's `__unix_sys`):
   - first the libraries' constructors (a library after those it imports
     from, depth first; within a cycle, in the order found);
   - then the app's;
   - at exit, the app's destructors, then the libraries' in reverse.
8. **Exceptions** (ARM): an ARM guest's supervisor gets the libraries'
   unwind table too (the bridge task slot's `lib_exidx_*`), so an
   exception thrown in one library is caught in another.
9. **At exit** the block goes back to the app area, with the libraries'
   code. Their unwind table is unregistered, and the window is reused by
   the slot's next app.

Each process gets its own copy of a library: its code in the block and its
globals in the window. Libraries are not shared between running apps yet.

## PSRAM

| PSRAM offset | Size | Use |
|---|---|---|
| 0 – 512 KB | 512 KB | L2 page tables |
| 512 KB – 1 MB | 512 KB | app area (app and library code) |
| 1 MB – 1.5 MB | 512 KB (`lib_area_kb`) | library windows, `lib_window_kb` (64 KB) per slot |
| 1.5 MB – 2.5 MB | 1 MB (`psram_heap_kb`) | ARM root: the apps' heap area (heaps grow there when the SRAM pool is full); swap on the RISC-V root |
| 2.5 MB – 8 MB | 5.5 MB | swap tier on the ARM root (1,408 slots of 4 KB); the RISC-V root's starts at 1.5 MB (6.5 MB, 1,664 slots) |

The swap tier starts where the windows end, after the ARM root's heap area
(`TLB_PSRAM_SWAP_OFF`, computed by `cmake/os-config.cmake`), so
`lib_area_kb` (and `psram_heap_kb` on ARM) is taken from the swap. It was
7 MB before.

## The fixtures (tests/rp2350-unix-mixt/libs)

The fixtures are SCL's (`SCL-TESTS-shared-new/relocatable-shared/test/
fixtures-src`), unchanged. `fmiface/` defines what SCL's test programs
("main") give them.

| Library | ISAs | Shows |
|---|---|---|
| `fmif` | both | main's symbols: `fm_var`, `fm_info`, `fm_callback`, `trace_*`, `AA`, `BB`, `s1`, `f`, `w` |
| `myl1`, `myl2` | both | constructors, `printf` in a library, `log`, `strcat`; they import from fmif |
| `prov`, `cons` | both | a library that imports from another |
| `c1`, `c2`, `cpp3` | ARM | a cycle; C++, hard float, `malloc` and `new` from the OS |
| `cppeh`, `ehx` | ARM | an exception thrown in cppeh and caught in ehx |
| `cppsh` | ARM | a C++ constructor, a vtable, `new`/`delete` |

The test apps (`check.h`: each returns its number of failed checks):

| App | Source | Checks |
|---|---|---|
| `myl-fmif-myl1-myl2-arm.elf`, `-riscv.elf` | `myl.c` | 8 |
| `pc-prov-cons-arm.elf`, `-riscv.elf` | `pc.c` | 1 |
| `cyc-fmif-c1-c2-cpp3-arm.elf` | `cyc.c` | 10 |
| `eh-cppeh-ehx-arm.elf` | `eh.c` | 3 |
| `sh-cppsh-arm.elf` | `sh.c` | 3 |

The expected values come from the sources, in each app's call order: they
were checked by building the same sources for the PC and running them. The
boot self-test runs every test app on both roots, the root's natively and
the other's as guests (3 checks each: exec, its checks pass, the app area
is as before). `shell.sh --all` builds
`libs/` and puts its `.lib` and `.elf` files on the card.

**Testing `m-riscv.lib` by hand** (ARM root, flashed with `--all`). On the
ARM root `myl-fmif-myl1-myl2-riscv.elf` is a guest, so `log` (called by
`myl1-riscv.lib`) can only come from `m-riscv.lib`:

1. In the shell: `rm m-riscv.lib`, then `exec myl-fmif-myl1-myl2-riscv.elf`:
   it fails with `unresolved import: log`.
2. From the PC: `./shell.sh --push tests/rp2350-unix-mixt/libs/m-riscv.lib`
   (73,684 B: it also checks that `rx` takes a file over 40 KB, step 2).
3. `exec myl-fmif-myl1-myl2-riscv.elf` again: its 8 checks print `[PASS]`
   and it exits with 0.

On the RISC-V root the same app is native and takes `log` from the OS, so
it does not need the library.
