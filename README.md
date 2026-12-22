---
title: "micro-os-tlb-smmu-code-reloc-dyn"
subtitle: "How it is built: xpm tools, cloning µOS++, patching, building with CMake, flashing and running (code-VMEM design + streamed SCL relocation)"
date: "21 December 2026"
---

# 1. What this is

`micro-os-tlb-smmu-code-reloc-dyn` is the copy of
`micro-os-tlb-smmu-elf-opt-dyn-share-stream_reloc` implementing the
**Code-VMEM-SMMU** design (`code-vmem-smmu.md`, see §3.1.3.1 and §11 for
status): the portable executable-code arena core (`tlb_smmu/code_vmem.c`,
host test `tests/code-vmem/`, 191 checks), the `code_arena_kb` PSRAM layout (current `os_config.json`: `512`; `0`
disables it), OS code-manager caches/hooks, `codetest` and the `code` shell
command (`info|stats|limit|evict|reset`), and the Flash-backed
persistent paged-app path: `UNIX_CODE_PAGED` for native **and guest** apps
(fixtures `tests/rp2350-unix-mixt/paged/`: direct `app_entry`, normal
libunix `main()`/crt0, and Level-2A overlay base + overlay A/B images, both
ISAs). Level-2A explicit overlays (`UNIX_CODE_OVERLAY`, `.overlay_pages`,
`sys_overlay_load`, guest RPC `RV_RPC_OVERLAY_LOAD = 31`,
`code_vmem_remap_pages`) let a paged app swap read-only overlay images
through a reserved window, so logical code can exceed the arena. For a
plain-English guide to normal big programs, the paged mode, overlay
windows and when overlays help big apps, see
[`docs/code_vmem_plain_english.md`](docs/code_vmem_plain_english.md). First `exec` stream-links a page-separated
app from FAT into a Flash `FK_APP` extent (store format
`dyn-share-objhdr-v5`) with a persistent per-page CRC-32 manifest verified
on every page-in and by `flash check`; later runs reuse the cached arena
`code_base` span. Fixed RO pages stay resident/pinned, RX pages stay trap
stubs and page in from Flash through a 4 KB SRAM staging buffer
(`s_code_stage`), and globals use a persistent PSRAM `Cache Data` block.
LRU eviction/refill (`code limit`, `code_vmem_can_evict`), BUSY retry,
fault diagnostics/timings, guest code-fault forwarding (`RV_RPC_CODE_FAULT`)
and full cleanup on exit/kill are implemented. Process admission is now
OS-decided at run time up to `MAX_PROC_SLOTS = 16`: descriptors are allocated
from the SRAM pool, library windows (`lib_area_kb / lib_window_kb`, 8 by
default) are allocated per library-using process, guest mailbox task IDs are
decoupled from process slots, and `max_procs` is only an optional cap
(default 0 = no cap). `code_arena_kb = 0` disables the arena and preserves the non-paged paths;
the current tree enables `512` for paged/overlay testing. Remaining future work: arbitrary-layout SCL page-aware loading,
PSRAM/SD code backings and libraries inside paged apps (see
`code-vmem-smmu.md` §11).
The parent tree was the copy of
`micro-os-tlb-smmu-elf-opt-dyn-share` with **streamed SCL relocation**:
the flash-cache miss path opens the app as a FAT byte source and streams
relocated code directly into the flash extent
(`measure_split_set_no_init` / `load_split_set_stream_no_init`, SCL patch
0007), without a whole-file RAM copy or the 256 KB PSRAM code-staging
copy. The 512 KB **PSRAM app area** at `0x11080000` remains for the
fallback RAM loader, temporary link buffers (FAT cluster map, chunk sink,
exidx scratch) and the cached apps' globals (last 256 KB, `Cache Data`).
The design is `docs/psram_flash_apps_design.md`. **Step 1
is implemented**: with PSRAM, `exec` runs cached apps from flash (or, as a
fallback, reads the file into the PSRAM app area's 256 KB code part), and
`free` shows the flash (kernel image, app store) and the app area. **Step 2 is implemented**: OS-decided dynamic process admission up to `MAX_PROC_SLOTS = 16` (`max_procs` defaults to `0`, meaning no optional cap; the board self-test spawns 12 concurrent apps on both roots),
each taking what it needs (globals, heap, stacks, process descriptor) from an **SRAM pool**
(up to 324 KB on ARM, 280 KB on RISC-V: one SRAM arena it shares with the
TLB frames, `docs/dynamic_design.md`) instead of a fixed slot; an app may
declare its needs with `UNIX_APP_NEEDS` (`docs/new_app.md`). Also new on this branch: **libraries** (`.lib`
files found by symbol at `exec`, `docs/libraries.md`), the **µOS++ API**
for native ARM apps (`docs/new_app.md`), and the build settings in
**`os_config.json`** (Section 6.6). **Steps 3 to 5 are implemented**: a
flash writer that runs from SRAM and parks Core 1, a **flash code cache**
(the first `exec` of an app opens it as a FAT source, measures and streams
its relocated code and its libraries' code directly into the 12 MB app
store at `0x10400000`; later `exec`s run it in place, its globals in a
PSRAM block), and **data files** in flash
(`flash put`, `sys_flash_map`, `sys_flash_mmap`). **Every app
is an `.ELF`**: an ELF relocatable object, a normal
C or C++ program with `main (argc, argv)` and `printf` (libunix), placed and
linked at `exec` by SCL's `scl::reloc`. ARM and RISC-V apps run on both
roots: natively when the app is of the root's ISA, else as a guest on
Core 1. C++ apps of both ISAs (globals, `new`/`delete`, exceptions, RTTI)
run on both roots: the C++ runtime is in each root's kernel for native
apps, in `arm_sup` for ARM guests and in `rv_sup` for RISC-V guests
(`docs/cpp_apps_design.md`, `docs/elf_combinations.md`). Libraries are
shared per process slot from flash, and a self-contained library carrying
the `.unix_share` marker is a **globally shared SMMU-aliased fixed-VA
library**: one flash code copy for every slot, writable data at fixed VRAM
virtual addresses mapped copy-on-write per process (`shc`, `cppsh` and
`shx` in `libs/`; the marker is a non-empty `.unix_share` ELF section in a
library source file, see `docs/libraries.md`; `PIC.md` section 8.8). All of newlib is one
library per ISA (`libc-arm.lib`, `libc-riscv.lib`; `docs/libraries.md`).
It is a self-contained, portable copy of **RP2350-UnixMixt**, the OS of
`mmu/tlb_smmu/tests/rp2350-unix-mixt` in the original tree. It runs on µOS++ IIIe SMP with
the software MMU library `libtlb_smmu`, and is built with CMake. One set of
sources gives two firmware images, called *roots*:

| Root   | CMake preset | Kernel cores  | Core 1 for apps of the other ISA  | Image |
|--------|--------------|---------------|-----------------------------------|-------|
| ARM    | `arm`        | 2x Cortex-M33 | Hazard3, for RISC-V apps (`rv_sup`) | `build/arm/rp2350-unix-lite.elf` |
| RISC-V | `riscv`      | 2x Hazard3    | Cortex-M33, for Arm apps (`arm_sup`) | `build/riscv/rp2350-unix-mixt-rv.elf` |

Each image always carries the guest supervisor for the other ISA. It can
also carry apps, which it writes to the SD card at every boot. By default
`shell.sh` builds none; `--all` puts in all of them (Section 7.7):
- the 20 built-in apps: 7 Arm and 7 RISC-V apps (`hello-arm.elf` …
  `quiet-riscv.elf`), the two 1000x1000 solvers, `mat-arm.elf` and
  `mat-riscv.elf`, the portable C++ two-thread solvers
  `smp_mat_cpp_arm.elf` / `smp_mat_cpp_rv.elf` (both built from the same
  `tests/rp2350-unix-mixt/solver/smp_mat_cpp.cpp`), and the portable C++
  shared-memory loop example `shm_cpp_prod-arm.elf` (ARM producer) /
  `shm_cpp_cons-riscv.elf` (RISC-V consumer), which runs until `'x'` is sent
  or received on either side;
- the standalone examples CALC, OPER, TPC and TPC-SPLIT, the C++ apps
  CPPDEMO and CPPEH, UOSAPI, an app that uses the µOS++ API, FMAP,
  which reads a data file of the flash app store, INSRAM, which asks
  for its code in SRAM, and BIG, a big app (code over 24 KB, file over
  40 KB). The `huge` fixture (`tests/rp2350-unix-mixt/huge/`) is a larger
  app (>300 KB loaded code, >500 KB file) for testing streamed relocation;
  it is built by its Makefile and can be added with `--app` (it is not in
  `--all`, so the default seeded set stays 92 files).
  (`tests/rp2350-unix-mixt/`, `docs/new_app.md`).

**Tested on the board:** both images were flashed and used with
`./shell.sh --root arm --mux` and `./shell.sh --root riscv --mux` (Waveshare
RP2350-PiZero, 16 December 2026). On 20 December 2026 the host stream test
(`measure`/`load_split_set_stream_no_init` compared byte-for-byte with the
RAM loader on ARM/RISC-V, exidx and huge fixtures), the host portability gate
(`42/42`), the code-VMEM host test (`191/191`), and the board suites passed:
with `code_arena_kb = 512` and all ten paged/overlay fixtures seeded, both
ARM and RISC-V `--all --test` passed `mux.py` 19/19 and `test-shell.py`
54/54 (52/52 with only the four paged fixtures), including LRU
eviction/refill, paged kill/arena-full cleanup, overlay A/B/A switching and
`flash check` CRC checks. Boot self-test totals: ARM 348 pass / 0 fail / 1
skipped with four paged fixtures, RISC-V 351 pass / 0 fail / 4 skipped with
all ten fixtures (341–342 with four paged fixtures; arena-off RISC-V `--all`:
321 pass / 0 fail / 4 skipped). The first boot after a fresh image is
slower while the flash cache fills; later boots with the same build are
fast.

The four steps, each described below:

```
 1. xpm install            compilers + OpenOCD      -> xpacks/.bin/
 2. scripts/clone-deps.sh  µOS++ IIIe SMP (git)     -> build/xpacks/@micro-os-plus/
    (+ patches)            cpu_online(), wake placement, PSRAM fixes, on branch tlb-smmu-local
 3. cmake --preset <root>  configure + build        -> build/<root>/*.elf
 4. ./shell.sh --root <root> [--mux]   build, flash with OpenOCD, open the terminal
```

`./shell.sh` does steps 1 to 3 by itself when something is missing. Nothing
in the project depends on a path of one machine: everything is relative to
this folder.

# 2. What you need on the PC

| Tool | Used for |
|---|---|
| `xpm` (Node.js package manager for xPacks), 0.23.2 or newer | installing the compilers and OpenOCD (Section 3) |
| `git` | cloning µOS++ (Section 4) |
| `cmake` ≥ 3.25, `ninja` | building (Section 6) |
| `python3` | `cmake/seed-apps.py`, and the host tools `mux.py`, `xfer.py`, `term.py` |
| a CMSIS-DAP probe (`0416:5951`, XV-Link) on the board's SWD and UART0 | flashing, and the serial terminal |

The compilers and OpenOCD are **not** taken from the system: xpm installs
them (Section 3).

**The SD card** needs two partitions: partition 1 FAT32 (the files and the
apps), partition 2 raw swap (1 GB). Prepare a blank card once, on Linux,
with the card in a USB reader:

```sh
lsblk                                        # find the card, e.g. /dev/sdX
sudo scripts/format-sdcard.sh /dev/sdX 1024  # ALL DATA ON IT IS ERASED
```

The script refuses a device that is not removable or has a partition
mounted, and asks you to type `YES`. Then it writes the MBR (4 MiB
aligned), formats partition 1 as FAT32 (label `RP2350DATA`, 32 KB
clusters), and makes partition 2 the swap area (1024 MiB by default; 16 to
1024). The board finds both partitions from the MBR at boot. It needs
`wipefs`, `sfdisk`, `mkfs.vfat` and `partprobe`.

# 3. The tools, with xpm

## 3.1 What xpm does here

xPacks are binary tool packages: GCC, OpenOCD, QEMU, CMake and others. `xpm`
installs them by version, the way `npm` installs JavaScript packages:
- **`package.json`** lists the versions a project needs;
- **`xpm install`** makes them available inside the project.

`package.json` pins the three tools both roots need:

```json
"xpack": {
  "minimumXpmRequired": "0.23.2",
  "devDependencies": {
    "@xpack-dev-tools/arm-none-eabi-gcc": "15.2.1-1.1.1",
    "@xpack-dev-tools/riscv-none-elf-gcc": "15.2.0-1.1",
    "@xpack-dev-tools/openocd": "0.12.0-7.1"
  }
}
```

| Tool | Why |
|---|---|
| Arm GCC `15.2.1-1.1.1` | the ARM root, and the Arm apps and `arm_sup` of the RISC-V root |
| RISC-V GCC `15.2.0-1.1` | the RISC-V root, and the RISC-V apps and `rv_sup` of the ARM root |
| OpenOCD `0.12.0-7.1` | flashing; it has the RP2350 target (`target/rp2350.cfg`) |

Each root needs **both** compilers: it also builds the apps of the other ISA.

## 3.2 Installing

```sh
cd micro-os-tlb-smmu-code-reloc-dyn
xpm install
```

`xpm install` works in two places:
1. **The global store `~/.local/xPacks/`.** It downloads each tool version
   that is not there yet. A version already there, for example installed for
   another project, is reused and not downloaded again.
2. **The project.** It links each tool into `xpacks/@xpack-dev-tools/<tool>`,
   and every executable into **`xpacks/.bin/`**:

```
xpacks/.bin/arm-none-eabi-gcc   -> ../@xpack-dev-tools/arm-none-eabi-gcc/.content/bin/arm-none-eabi-gcc
xpacks/.bin/riscv-none-elf-gcc  -> ../@xpack-dev-tools/riscv-none-elf-gcc/.content/bin/riscv-none-elf-gcc
xpacks/.bin/openocd             -> ../@xpack-dev-tools/openocd/.content/bin/openocd
```

`xpacks/` is in `.gitignore`: each machine creates it with `xpm install`.

## 3.3 Who uses `xpacks/.bin`

- **`CMakePresets.json`** puts `${sourceDir}/xpacks/.bin` first in `PATH`, so
  the toolchain files find `arm-none-eabi-gcc` / `riscv-none-elf-gcc` there.
  CMake stores the full path of the compiler it found.
- **`CMakeLists.txt`** stops configuring if that compiler is not in
  `xpacks/.bin`, so a system compiler is never used by mistake.
- **`cmake/guest-apps.cmake`** finds the compilers for the apps
  (`ARM_GCC`, `RV_GCC` and the two `objcopy`) only in `xpacks/.bin`.
- **`shell.sh`** puts `xpacks/.bin` first in `PATH`, runs `xpm install` if
  one of the three tools is missing there, and flashes with
  `xpacks/.bin/openocd`. `OPENOCD=<file>` overrides it.

## 3.4 Changing a tool version

1. Edit the version in `package.json`.
2. Run `xpm install` again.
3. Start the builds from scratch, so CMake takes the new compiler:

```sh
cmake --fresh --preset arm
cmake --fresh --preset riscv
```

To rebuild the links from nothing, run `rm -rf xpacks && xpm install`. This
deletes only the links; the global store keeps the tools.

# 4. Cloning µOS++ IIIe SMP

## 4.1 The procedure: `scripts/clone-deps.sh`

```sh
scripts/clone-deps.sh            # default folder: build
```

It clones **only the packages the two roots use**, from
`https://github.com/dan-maio`. They go into `build/xpacks/@micro-os-plus/`:

| Package (git repository) | Branch | Gives (CMake INTERFACE target) | Used by |
|---|---|---|---|
| `micro-os-plus-iii` | `smp-2026-11-27` | `micro-os-plus::iii`: the kernel; plus the board files in its `tests/platforms/` | both roots |
| `micro-os-plus-iii-cortexm` | `smp` | `micro-os-plus::cortexm-rp2350`: the Cortex-M33 port, RP2350 variant | ARM root |
| `micro-os-plus-iii-devices-rp2xxx` | `smp` | `micro-os-plus::soc-rp2350`: the RP2350 CMSIS device headers, `system_rp2350.c` | ARM root |
| `micro-os-plus-iii-riscv` | `smp` | `micro-os-plus::riscv`: the RISC-V port | RISC-V root |

The `build/xpacks/@micro-os-plus/<package>` folder layout is the one that
`xpm run link-deps` creates in the µOS++ tests. Each package keeps its own
`CMakeLists.txt`, and the project uses it as it is (Section 6.2).

## 4.2 Details

- **Real clones:** these are full git clones of their branches, so
  `git log`, `git diff` and `git pull` work in them.
- **Re-running:** running the script again is safe. A package already cloned
  is left alone, and the patches are not applied twice (Section 5).
- **Other branches or a mirror:** set them from the environment:

```sh
UOS_GIT_BASE=https://github.com/dan-maio \
UOS_KERNEL_BRANCH=smp-2026-11-27 UOS_CORTEXM_BRANCH=smp \
UOS_RISCV_BRANCH=smp UOS_RP2XXX_BRANCH=smp  scripts/clone-deps.sh
```

- **Starting over:** `rm -rf build/xpacks`, then run the script again. The
  build folders `build/arm` and `build/riscv` can stay.

# 5. Patching the kernel

## 5.1 The six patches

`main.cpp` needs two kernel changes that are not on the dan-maio branch, and
the platforms' PSRAM and Core 1 launch code get three fixes, and a mutex
built before the scheduler starts takes no kernel lock. They are kept as
`git format-patch` files in `patches/micro-os-plus-iii/`:

| Patch | Files | What it does |
|---|---|---|
| `0001-rtos-SMP-CPU-hot-plug-scheduler-cpu_online.patch` | `include/cmsis-plus/rtos/os-sched.h`, `src/rtos/os-core.cpp`, `src/rtos/os-thread.cpp` | `scheduler::cpu_online (cpu, false/true)` takes a CPU out of thread scheduling and brings it back, without touching any thread's affinity. An offline CPU runs only its idle thread. `cpu_online (cpu)` reads the state. |
| `0002-rtos-SMP-wake-placement-a-woken-thread-goes-to-an-id.patch` | `src/rtos/os-thread.cpp` | In `thread::resume()`, a woken thread is offered first to another online CPU that is idle (an IPI to it). Without this, every woken thread lands on the CPU that runs the clock. |
| `0003-pico2-psram-no-on-a-volatile-loop-counter-C-20-Wvola.patch` | `tests/platforms/cortexm-pico2/glue/psram.cpp`, `tests/platforms/riscv-pico2/src/psram.cpp` | The PSRAM reset delays no longer use `++` on a volatile counter (deprecated in C++20, `-Wvolatile`); the delays are the same. |
| `0004-cortexm-pico2-psram-really-drain-the-direct-mode-RX-.patch` | `tests/platforms/cortexm-pico2/glue/psram.cpp` | ARM root: `(void) reg (QMI_DIRECT_RX)` did not read the register in C++, so the RX FIFO was never drained (after the reset commands and the ID read's header). A `drain_rx ()` helper reads it, as the RISC-V platform does. |
| `0005-cortexm-pico2-multicore-no-on-a-volatile-guard-count.patch` | `tests/platforms/cortexm-pico2/glue/multicore.cpp` | ARM root: the Core 1 launch's guard counter no longer uses `++` on a volatile (`-Wvolatile`); the same wait. |
| `0006-rtos-mutex-no-kernel-lock-before-the-scheduler.patch` | `src/rtos/os-core.cpp`, `src/rtos/os-mutex.cpp` | A mutex constructed before the scheduler runs (a static one, before `main`) no longer calls `resume_all ()`: its list is empty, and taking the SMP kernel lock there can deadlock on the RP2350's hardware spinlock while the other core is still in its boot ROM. |

`main.cpp` calls `cpu_online (1, false)` before Core 1 switches ISA to run a
guest app, and `cpu_online (1, true)` when Core 1 comes back. Meanwhile
Core 0 runs every thread.

## 5.2 How they are applied

After cloning, `clone-deps.sh` does this in the kernel clone:

```sh
git switch -c tlb-smmu-local               # a local branch on smp-2026-11-27
git am patches/micro-os-plus-iii/*.patch   # one commit each, author and message kept
```

- **If a patch does not apply:** the script undoes the `git am`, deletes the
  branch and stops with an error.
- **Already patched:** if the branch `tlb-smmu-local` exists, only the
  patches whose subject is not on it yet are applied (so a new patch reaches
  an existing clone at the next run); with none missing, nothing is done.
- **To see them:**

```sh
git -C build/xpacks/@micro-os-plus/micro-os-plus-iii log --oneline -5
```

## 5.3 Where the patches come from

Patches 1 and 2 are the commits `94f3ae66` (`cpu_online()`) and `aa8d0247`
(wake placement) of the local µOS++ work tree, rebased onto
`smp-2026-11-27`; patches 3 and 4 were made in the clone's
`tlb-smmu-local` branch.
- **Patch 1** applied as it was.
- **Patch 2** had one moved context line. The code change is the same.

To refresh them after changing the kernel branch:
1. Apply them there, fixing any conflict by hand.
2. Run `git format-patch <branch>..tlb-smmu-local` again into
   `patches/micro-os-plus-iii/`.

# 6. Building with CMake

## 6.1 The commands

```sh
cmake --preset arm   && cmake --build --preset arm     # -> build/arm/rp2350-unix-lite.elf
cmake --preset riscv && cmake --build --preset riscv   # -> build/riscv/rp2350-unix-mixt-rv.elf
```

`CMakePresets.json` defines, for each root:
- the generator, Ninja;
- the build folder, `build/arm` or `build/riscv`;
- the toolchain file: `cmake/toolchains/arm-none-eabi-gcc.cmake` or
  `riscv-none-elf-gcc.cmake`, copied from the µOS++ tests;
- `PATH`, with `xpacks/.bin` first;
- `INTERACTIVE_SHELL=ON`.

The ISA of a build is the toolchain's: `CMAKE_SYSTEM_PROCESSOR` is `arm` or
`riscv`.

### Host-Linux portability gate

Every C/C++ app and library source must also build and run on hosted Linux.
The host build uses `tests/rp2350-unix-mixt/host/unix_host.h` (shimming
libunix with POSIX/threads/SHM) and builds all apps, library fixtures and
library test apps as Linux binaries/shared objects:

```sh
make -C tests/rp2350-unix-mixt/host test
# portable code-arena core test (191 checks):
make -C tests/code-vmem test
```

See `tests/rp2350-unix-mixt/host/README.md` and `docs/new_app.md` §2.1.

## 6.2 What the configure step does (`CMakeLists.txt`)

1. **Checks** that the compiler is the xPack in `xpacks/.bin` (Section 3.3).
2. **Reads the options** (Section 6.5).
3. **Adds the µOS++ clones** with `add_subdirectory()`. The ARM root adds
   `micro-os-plus-iii`, `-cortexm` and `-devices-rp2xxx`; the RISC-V root
   adds `micro-os-plus-iii` and `-riscv`. If one is missing, configuring
   stops: "run scripts/clone-deps.sh first".
4. **Defines the board** `micro-os-plus::board` with
   `cmake/board-rp2350-arm.cmake` or `cmake/board-rp2350-riscv.cmake`.
5. **Adds the MMU library** `tlb-smmu::tlb-smmu` (`tlb_smmu/CMakeLists.txt`).
6. **Reads `os_config.json`** and writes `gen/os_config.h`
   (`cmake/os-config.cmake`, Section 6.6).
7. **Adds the apps** and the seed header (`cmake/guest-apps.cmake`).
8. **Defines the OS image** (`add_executable`): `main.cpp` and `fat32.cpp`,
   linked with `tlb-smmu::tlb-smmu`, `micro-os-plus::board` and `-lm`.

## 6.3 The libraries: µOS++-style INTERFACE targets

Everything is an **INTERFACE library**, as in µOS++. A target only lists its
sources, include folders, definitions and flags. Its sources are compiled
into the image that links it, with the image's flags (`-O2 -g3`, `gnu11` /
`gnu++20`, `-ffunction-sections`, ...), so there is no static library.

| Target | Defined in | Contents |
|---|---|---|
| `micro-os-plus::iii` | the kernel clone | the µOS++ IIIe SMP kernel, with the patches |
| `micro-os-plus::cortexm-rp2350` | `micro-os-plus-iii-cortexm` | Cortex-M33 port (`os-core-rp2350.cpp`, `semihosting-exit.cpp`) |
| `micro-os-plus::soc-rp2350` | `micro-os-plus-iii-devices-rp2xxx` | RP2350 device headers, `system_rp2350.c` |
| `micro-os-plus::riscv` | `micro-os-plus-iii-riscv` | RISC-V port (startup, trap, CLINT, ...) |
| `micro-os-plus::board` (ARM) | `cmake/board-rp2350-arm.cmake` | the kernel's `tests/platforms/cortexm-pico2` files (multicore, PSRAM, UART, clocks, LED, `boot.S`, vectors), the pins, the clock (`PICO2_SYS_CLK_KHZ`), `-mcpu=cortex-m33 -mfloat-abi=hard` |
| `micro-os-plus::board` (RISC-V) | `cmake/board-rp2350-riscv.cmake` | the kernel's `tests/platforms/riscv-pico2` files, `tests/rp2350-unix-mixt/root-rv/include` (`os-app-config.h`), the pins, the clock, `-march=rv32ima_..._zcmp` |
| `tlb-smmu::tlb-smmu` | `tlb_smmu/CMakeLists.txt` | `libtlb_smmu`: the core, the VMA and SHM code, plus `tlb_mpu.c` / `tlb_fault_m33.S` (Arm) or `tlb_pmp_rv.c` (RISC-V), the tiered swap, and the SD backend chosen by `SD_PIO_SDIO` |

**SRAM placement.** The linker scripts keep the MMU code in SRAM:
- `tests/rp2350-unix-lite/unix.ld` for the ARM root;
- `tests/rp2350-unix-mixt/root-rv/unix_rv.ld` for the RISC-V root.

They select its objects by path, `*/tlb_smmu/src/*`, in place of the old
archive name `libtlb_smmu.a`.

## 6.4 The apps and the seed header (`cmake/guest-apps.cmake`)

The apps are freestanding: no kernel, no libc. Every one is an `.ELF`,
a relocatable object with `main (argc, argv)` and libunix. With PSRAM,
`exec` runs it from the flash code cache if it is there (steps 4–5); on a
miss it opens the file as a FAT byte source and streams the relocated code
and its exports directly into a flash extent (SCL
`measure_split_set_no_init` / `load_split_set_stream_no_init`), keeping
only the small writable sections in RAM and the globals in PSRAM. Without
the cache (or when a cache build fails) it reads the file into the fallback
PSRAM app-area code part (256 KB at `0x11080000`), places its code there,
its globals + heap in one SRAM pool block and its main stack in a second
pool block; without PSRAM it reads it into the pool's largest free block
and places everything there, so the fallback file must fit in that block. The seed
header accepts files up to the app store size (12 MB) rather than the
root's pool; the linker still checks the kernel image fits below the app
store. Half of them are for the other ISA, so they are built with custom
commands that call both compilers from `xpacks/.bin`: `app_elf()` builds
libunix for both ISAs, links each app with it (`gcc -r`, `apps/app_elf.ld`)
and strips it. `sup_bin()` builds the guest supervisor, the one raw binary
left (not an app, not a file on the card):

| Built | From | Flags |
|---|---|---|
| 7 Arm apps + `mat_arm` | `tests/rp2350-unix-lite/apps/*.c`, `tests/rp2350-unix-mixt/solver/mat_arm.c` | Cortex-M33, hard float, `-Os -fno-pic -mlong-calls`, `-r`, `apps/app_elf.ld` |
| 7 RISC-V apps + `mat_rv` | `tests/rp2350-unix-lite/apps_rv/*.c`, `solver/mat_rv.c` (+ `-lgcc`, soft float) | `rv32imac_zba_zbb_zbs`, `-Os -mcmodel=medany -mno-relax`, `-r`, `apps/app_elf.ld` |
| `smp_mat_cpp_arm` / `smp_mat_cpp_rv` (C++) | one source, `tests/rp2350-unix-mixt/solver/smp_mat_cpp.cpp` | same CPU/ELF flags plus `-std=gnu++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit`; RISC-V links `libgcc-app-rv.a` (without its DWARF unwinder) |
| `shm_cpp_prod-arm` / `shm_cpp_cons-riscv` (C++) | `tests/rp2350-unix-mixt/shm_cpp/shm_cpp.h` + `prod.cpp` (ARM) / `cons.cpp` (RISC-V) | same C++ flags; portable C++ shared-memory producer/consumer loop with short consumer timeout, exit on `'x'` sent or received |
| `rv_sup` (ARM root only; with the C/C++ runtime of RISC-V guests) | `tests/rp2350-unix-lite/rv_sup/` | `rv_sup.ld`: 8 KB at `0x2007C000` (SRAM), its C++ runtime (libsupc++, the DWARF unwinder) at `0x103F0000` (flash, in the ARM root's image) |
| `arm_sup` (RISC-V root only; with the C++ runtime of ARM guests) | `tests/rp2350-unix-mixt/arm_sup/` | `arm_sup.ld`, at `0x2007A000` (20 KB) |

Only the apps chosen with `APPS` (default `all`) are built. The prebuilt
files of `EXTRA_APPS` are added to them (Section 7.7). `cmake/seed-apps.py`
then packs them into `build/arm/gen/seed_apps.h`
(`build/riscv/gen/seed_apps_rv.h` for the RISC-V root): one array per app,
plus a table `g_seed_apps[]` of names, data and sizes (`SEED_NAPPS` rows).
The guest supervisor gets its own array (`g_seed_rv_sup_bin[]` /
`g_seed_arm_sup_bin[]`; `rv_sup`'s flash part, `g_seed_rv_sup_xip_bin[]`,
is placed at `0x103F0000` by `unix.ld`). `main.cpp` includes the header, so the apps are
inside the firmware. At every boot, `main.cpp` writes every app in the table
to the FAT32 partition of the SD card.

### 6.4.1 Build categories and host apps

The project builds three different kinds of binaries, plus two kinds of
tests. They must not be confused: only the **built-in** apps are compiled by
CMake into the firmware, while the **standalone** apps and libraries are built
by their own Makefiles and are only added to the image/card by `shell.sh`
options. The **host** build is a separate Linux portability test, not an
RP2350 executable.

| Category | Source | Built by | Output location | Use |
|---|---|---|---|---|
| **Built-in apps** | `tests/rp2350-unix-lite/apps/`, `apps_rv/`, `tests/rp2350-unix-mixt/solver/`, `tests/rp2350-unix-mixt/shm_cpp/` | CMake `cmake/guest-apps.cmake` (`BUILTIN_APPS`) | `build/<root>/apps/<name>.ELF` (and `.elf.full` intermediate) | Embedded in the firmware image; selected by `APPS` / `--apps` / `--all` and seeded to FAT32 at every boot |
| **Standalone examples** | `calc/`, `oper/`, `tpc/`, `tpc-split/`, `cppdemo/`, `cppeh/`, `uosapi/`, `fmap/`, `insram/`, `big/` | Their local `Makefile` | Inside each source folder (`*.elf`, `*.lib`) | Added with `shell.sh --all` (`EXTRA_APPS`) or copied once with `--push` |
| **Library test fixtures/apps** | `tests/rp2350-unix-mixt/libs/` | `libs/Makefile` | Inside `libs/` (`*-arm.lib`, `*-riscv.lib`, `*.elf`) | Shared-library tests (`sa`, `sb`, `sh`, `cb`, `shx`, `myl`, `pc`); added with `--all` or `--push` |
| **Host apps & libraries** | Same C/C++ app/library sources, plus `tests/rp2350-unix-mixt/host/` | `make -C tests/rp2350-unix-mixt/host` (host `gcc`/`g++`) | `build/host/bin/`, `build/host/lib/` | Linux portability gate only; never embedded in the firmware or put on the SD card |
| **Board tests** | `mux.py --test`, `test-shell.py` | Python scripts on the PC | Host side; talk to the board over UART0 | `shell.sh --root <root> --flash --test` |
| **Host tests** | `tests/rp2350-unix-mixt/host/run_host_tests.py` + host shim `unix_host.h` | `make -C tests/rp2350-unix-mixt/host test` | `build/host/run/` | Run the app/library logic on Linux without a board |

**Built-in apps** (`hello`, `vmem`, `smp`, `prod`, `cons`, `quiet`, `case`,
`mat_arm`, `mat_rv`, `smp_mat_cpp_arm`, `smp_mat_cpp_rv`, `shm_cpp_prod-arm`,
`shm_cpp_cons-riscv`) are compiled by
CMake into `build/<root>/apps/`, packed into `gen/seed_apps*.h`, and copied
onto the SD card at boot only when selected. They are part of the firmware
image.

**Standalone apps** and **library fixtures** are normal Makefile programs:
they keep their output in their source folders, and `shell.sh --all` builds
them with `make` and passes them to CMake as `EXTRA_APPS`. They are not
compiled by CMake's `BUILTIN_APPS` rules. `--push` copies a single file to
the card without reflashing.

**Host apps** are the same sources compiled as ordinary Linux executables
and shared libraries with `tests/rp2350-unix-mixt/host/unix_host.h` under
`#ifdef __linux__` instead of libunix. The shim maps the small libunix
surface onto POSIX (pthreads, `mmap`/`malloc`, POSIX shared memory, flat
files, `SIGINT`/`SIGTERM` stop requests, atomic adds) and `sys_getasid()`
returns 1; host `mmap` treats `MAP_FIXED` as a hint. The host build is a
**portability and logic gate**, not an RP2350 emulator: it does not emulate
the MMU/SD swap, guest supervisors, hardware registers, or flash app store.
Target `.ELF` files cannot be executed directly on Linux; the host gate
rebuilds the sources with the host compilers and runs them under
`build/host/bin/`. The target-only newlib shim (`libs/libc/sys.c`) is empty
on Linux, and host builds use the system libc.

## 6.5 Options

Give them with `-D` when configuring. `shell.sh` passes its own options this
way. Changing one reconfigures the same build folder, and Ninja recompiles
only what changed.

| Option | Default | Meaning |
|---|---|---|
| `SYS_KHZ` | `250000` | system clock, kHz |
| `SD_SPI_MHZ` | `42` | SD clock, MHz (`shell.sh --sd-mhz`) |
| `SD_PIO_SDIO` | `OFF` | `ON` = PIO0 4-bit SDIO instead of SPI1 (`--sdio`) |
| `INTERACTIVE_SHELL` | `ON` in the presets | `OFF` = the self-test image |
| `EXTRA_DEFS` | empty | extra definitions, a `;` list, e.g. `UNIX_SWAP_KIND=TLB_SWAP_SDCARD` |
| `APPS` | `all` (`shell.sh`: `none`) | built-in apps in the image and on the card: `all`, `none`, or names (`--all`, `--apps`, Section 7.7) |
| `EXTRA_APPS` | empty | your own prebuilt apps, absolute paths, a `;` list (`--app`, Section 7.7) |
| `UOS_XPACKS_DIR` | `build/xpacks` | where `@micro-os-plus/` is |

The OS's sizes are not `-D` options: they are in **`os_config.json`**
(Section 6.6).

Example, an SDIO image at 25 MHz:

```sh
cmake --preset arm -DSD_PIO_SDIO=ON -DSD_SPI_MHZ=25 && cmake --build --preset arm
```


## 6.6 The OS constants (`os_config.json`)

The sizes the OS is built with are in `os_config.json`, at the top of the
folder. At configure time `cmake/os-config.cmake` reads it, checks it, and
writes `build/<preset>/gen/os_config.h`: one `#define` per key, the key in
upper case (`max_procs` → `MAX_PROCS`). `main.cpp`, `rv_sup` and `arm_sup`
include that header; `xfer.py` reads the file for its size limit. Editing
the file re-runs the configure step at the next build; a value the code
cannot take (an app area outside PSRAM's free gap, a frame count that is
not a multiple of 4 KB, too many guest tasks for the mailbox, ...) stops
the configure step with a message. A value is a number, or a `"0x..."`
string; each key has a `doc` line.

| Key (`os_config.json`) | Value | Meaning |
|---|---|---|
| `frames_kb` | `128` | SRAM page frames of the TLB (4 KB each); with the pool, one SRAM arena |
| `frames_min_kb` | `64` | the TLB's floor in the arena: what it keeps however much the pool takes |
| `max_procs` | `0` | optional compatibility cap on live processes; `0` = OS decides from runtime resources (up to the explicit `MAX_PROC_SLOTS = 16` bound). Process descriptors (~0.9 KB each) are allocated from the SRAM pool on admission and freed on reap; library windows, guest tasks and TLB thread binds are separate runtime resources |
| `default_stack_kb` | `16` | main-thread stack of an app that declares none (`UNIX_APP_NEEDS`, `docs/new_app.md`) |
| `thread_stack_kb` | `4` | second-thread stack of an app that declares none; taken from the pool at `thread_create` |
| `default_heap_kb` | `8` | heap of an app that declares none (both ISAs) |
| `uos_threads_per_proc` | `2` | threads an app may create through the µOS++ API (ARM root), besides its main and second threads; their stacks come from its heap (`docs/psram_flash_apps_design.md`, "The µOS++ API for apps"). libtlb_smmu gets `MAX_PROC_SLOTS × (2 + this)` thread binds: 64, checked on bind |
| `sram_pool_kb_arm`, `sram_pool_kb_riscv` | `260`, `216` | the SRAM pool of each root: apps' heap and main-stack blocks (on cached apps globals are in PSRAM `Cache Data`; on PSRAM fallback globals+heap share a block; without PSRAM code+globals+heap+stack share one block), second-thread stacks, and the `rx` / `tx` buffer. Smaller on RISC-V, which keeps the rest of RAM for its µOS++ heap |
| `guest_max_tasks` | `6` | mailbox task slots for guests on Core 1: allocated dynamically per guest process, independent of the process-slot index; 1 to 11 (the 1 KB mailbox) |
| `app_area_base`, `app_area_kb` | `"0x11080000"`, `512` | the PSRAM app area (inside PSRAM's free gap `0x11080000`–`0x110FFFFF`): its last 256 KB hold the globals of the apps cached in flash (`Cache Data`); the first 256 KB hold fallback RAM-loaded code and temporary streaming buffers (FAT cluster map, SCL sink/scratch, exidx scratch) |
| `app_area_align`, `app_area_blocks` | `32`, `96` | app-area block alignment, blocks in use at once |
| `lib_window_base`, `lib_window_kb`, `lib_area_kb` | `"0x11100000"`, `64`, `512` | the libraries' globals: a runtime bitmap of `lib_area_kb / lib_window_kb` windows (8 × 64 KB by default), allocated only when a process actually uses `.lib` files and freed at exit ([docs/libraries.md](docs/libraries.md)); the PSRAM heap area follows them |
| `psram_heap_kb` | `1024` | ARM root: the PSRAM where native/guest heaps grow when the SRAM pool is full, at `0x11180000`; with `code_arena_kb = 0` (arena off) the swap starts after it (5.5 MiB nominal, 1,400 usable 4 KB slots after the top 32 KiB bitmap). The RISC-V root keeps it as swap (6.5 MiB nominal, 1,656 usable slots). A non-zero code arena and metadata are inserted before the swap tier and reduce it |
| `code_arena_kb` | `512` | executable code arena after the PSRAM heap/library area, taken from the swap tier (multiple of 4 KB; current `os_config.json` sets `512` = 128 pages; `0` disables the arena/runtime). Derived `CODE_ARENA_BASE`, `CODE_ARENA_PAGES`, `CODE_ARENA_META_KB`, `CODE_ARENA_STAGING_BASE` (reserved 4 KB PSRAM metadata staging slot; active page-in staging uses a 4 KB SRAM buffer that reduces the shared SRAM arena by 4 KB when enabled) and `CODE_ARENA_DESC_BASE` (16 bytes/page descriptor table) point at the region; `TLB_PSRAM_SWAP_OFF` and generated `PSRAM_SWAP_MB_STR` move accordingly. When enabled, `UNIX_CODE_PAGED` native and guest apps (`tests/rp2350-unix-mixt/paged/`) use Flash-backed persistent paged images with per-page CRC-32 verification, SRAM staging, LRU eviction/refill and a persistent PSRAM `Cache Data` globals block, reusing the cached arena `code_base` span on later runs; `UNIX_CODE_OVERLAY`/`sys_overlay_load()` swap read-only overlay images through a reserved window; `codetest` and `code [info|stats|limit <n>|evict <pid> [page]|reset]` probe it. With `code_arena_kb = 512`, `free` reports SRAM frames 96/96 on ARM and 85/85 on RISC-V. See `code-vmem-smmu.md` §11 |
| `flash_base`, `flash_mb` | `"0x10000000"`, `16` | the flash |
| `app_store_base`, `app_store_mb` | `"0x10400000"`, `12` | the flash app store: the code cache and the data files (steps 3–5) |

The current tree enables `code_arena_kb = 512` (128 PSRAM pages), which
shifts the PSRAM swap tier to **5.0 MB on ARM / 6.0 MB on RISC-V** and the
shared SRAM arena to **384 KB / 96 frames ARM** and **340 KB / 85 frames
RISC-V**. With `code_arena_kb = 0` (arena off) those baseline sizes stay
5.5 / 6.5 MB and 388 / 344 KB. On 20–21 December 2026 the board was tested
at `code_arena_kb = 512` with all ten paged/overlay fixtures seeded:
both ARM and RISC-V roots passed `--test` (19/19 mux and **54/54** shell
tests), the RISC-V `--all` boot self-test passed **351 pass / 0 fail / 4
skipped**, the ARM four-paged-fixture run passed **348 pass / 0 fail / 1
skipped**, and all four native/guest paged fixtures plus both overlay
fixtures passed (`PAGED OK`, `PAGED MAIN OK`, `PAGED OVERLAY OK`, cached
entry/overlay reuse, LRU eviction/refill, kill/arena-full cleanup and
`flash check` CRC verification). The arena-off RISC-V `--all` boot passed
321 / 0 fail / 4 skipped. The current all-ten-fixture images (102 seeded
files) end at ARM `0x1028a784` and RISC-V `0x1029dc70`; the 92-file
arena-off baseline ends at `0x1021d97c` / `0x1022ff20` (four paged
fixtures: `0x10260740` / `0x10272cf0` at 0 and `0x10264ec4` / `0x10277c30`
at 512 KB). The first boot after a fresh image is slow while the flash cache
fills. Section 6.6.1 says what each change costs and what checks it; exact
commands and expected output are in §7.5.1.

### 6.6.1 Changing a value: what is safe, what is not

**Who checks what.** Three checks run at build time; at run time `exec`
also performs OS-side admission (descriptor, SRAM pool, library window,
TLB space/binds, guest task, code-arena span) and returns a clear error
when a resource is short:

| When | What it refuses |
|---|---|
| configure (`cmake/os-config.cmake`) | a key missing or not a number; `frames_kb` not a multiple of 4 or above 2048 (`TLB_MAX_FRAMES` 512); `max_procs` outside 0..16; `MAX_PROC_SLOTS × (2 + uos_threads_per_proc)` above 64 (libtlb_smmu's thread binds; 64 now); `default_stack_kb` or `thread_stack_kb` 0 or above 64; a pool not a multiple of 4, or smaller than `default_stack_kb + default_heap_kb + thread_stack_kb`; `guest_max_tasks` outside 1..11; `app_area_align` not a power of two, or below 8; `app_area_base` not aligned to it; an app area outside PSRAM's free gap `0x11080000`–`0x110FFFFF`, or under 320 KB (256 KB of it hold the cached apps' globals); `app_area_blocks` below 2; `lib_window_base` not `0x11100000`; `lib_window_kb` not a multiple of 4; `lib_area_kb` not a multiple of `lib_window_kb`, above 4096 or smaller than one window; `psram_heap_kb` not a multiple of 4; `code_arena_kb` not a multiple of 4, above 4096, above 65535 pages, or `lib_area_kb + psram_heap_kb + code_arena_kb + code-arena metadata` above 4096 (the metadata is a 4 KB PSRAM staging slot plus 16 bytes per code page, rounded to 4 KB); an app store not 4 KB aligned or outside the flash |
| compile | the mailbox above 1 KB; fewer thread binds than `MAX_PROC_SLOTS × kMaxThreadsPerProc`; an app area under 320 KB; `guest_max_tasks` is decoupled from `max_procs` |
| link | ARM root: SRAM overflow (`region 'RAM' overflowed`). RISC-V root: less than 16 KB of µOS++ heap left. Both: the kernel image running into the app store |

**The SRAM budget.** The fixed costs are the SRAM arena (`frames_kb` + the
pool of the root: the TLB uses what the pool does not hold, at least
`frames_min_kb`) and the small `s_procs[16]` pointer table; descriptors
(~0.9 KB each), process blocks and library-window metadata are allocated at
run time, and descriptors come from the SRAM pool. The pool is shared at run
time: on the cache path an app takes
separate heap and main-stack blocks (its globals are in PSRAM `Cache Data`
or a library window/fixed VA); on the PSRAM fallback it takes a globals+heap
block and a main-stack block; without PSRAM code+globals+heap+stack take one
block. A second thread's stack is another block while that thread exists.
With the defaults an ARM app with PSRAM takes about 24 KB (8 KB heap + 16 KB
stack) plus its ~0.9 KB descriptor in the pool; without PSRAM add its code.
`exec` refuses an app that does not fit, naming what it needs and the
largest free block. What is left with today's values (the `--all` build):

| Root | Spare SRAM | So |
|---|---|---|
| ARM | ~2.5 KB (2,512 B) spare above the heap limit (RAM ends at `0x2007C000`; current `.bss` ends `0x2007162C`, µOS++ heap `0x20071630`–`0x20079630` is 32 KB, boot stack `0x20079630`–`0x2007B630` is 8 KB; `s_procs` is a 64 B pointer table and descriptors come from the pool) | small margin; the arena is 384 KB at current `code_arena_kb = 512` (388 KB with arena off) |
| RISC-V | the µOS++ heap is the rest of RAM between the boot stacks and `arm_sup`: 53,968 B (`0x2006CD30`–`0x2007A000`) with the 12 KB main-thread stack allocated from it; peak use over the `--all` self-test is 45,696 B, and the link refuses less than 46 KB | ~8 KB margin after the 12 KB main-thread stack |

The RISC-V heap is used at run time (µOS++, `new`). The ARM root runs
with 32 KB (its shell thread has a 16 KB stack from it); the RISC-V root
is tested with about 45 KB. Spend that margin with care.

**Key by key:**

| Key | Change freely? | What a change does |
|---|---|---|
| `frames_kb` | yes, within the SRAM budget | fewer frames: more VRAM pages swapped to PSRAM/SD (slower); more: less SRAM for the rest. The boot self-test, `mux.py --test` and `test-shell.py` follow the value (they check that all frames are free, `N/N`) |
| `max_procs` | yes, 0 to 16 | optional compatibility cap on concurrent processes; `0` (default) means the OS decides from runtime resources up to `MAX_PROC_SLOTS = 16`. Descriptors (~0.9 KB each) come from the SRAM pool on admission (freed on reap); each process also uses `2 + uos_threads_per_proc` thread binds from the 64-entry fixed port table (`DL_EXIDX_MAX = 64`). More processes share the same pool/windows/code arena. The `--all` self-test spawns 12 concurrent `case` apps on both roots (`12 × 20.5 KB + descriptors` fits the 260/276 KB pools); above 8 apps run headless (8 mux channels), and guest apps are limited by `guest_max_tasks` (default 6, max 11) independently of `max_procs` |
| `default_stack_kb` | with care | the main-thread stack of every app that declares none, native or guest. The built-in apps are tested with 16 KB; a stack overflow is not caught at build time and can corrupt memory at run time |
| `thread_stack_kb` | with care | the second thread of a native app that declares none (`tpc-arm`, the two-thread tests); tested with 4 KB, same risk |
| `default_heap_kb` | with care | the starting heap of an app that declares none (both ISAs); it grows up to 7 extra native regions or 4 guest regions, and `new` / `malloc` fail only when the pool and PSRAM heap are full. The built-in apps are tested with 8 KB; `uosapi-arm.elf` declares none and checks growth |
| `uos_threads_per_proc` | yes, within the binds | configure checks `MAX_PROC_SLOTS × (2 + n) ≤ 64` (16 × 4 = 64 at the default 2). Each costs 24 B of SRAM per process and a thread bind; the threads' stacks come from the app's heap, 4 KB each unless the app asks for another size. Only 2 has been tested |
| `sram_pool_kb_arm`, `sram_pool_kb_riscv` | yes, within the SRAM budget | smaller: fewer apps at once and a smaller largest app without PSRAM. The seed limit no longer follows the pool (seeded files are up to the app store size; the linker still checks the kernel image fits below the store). ARM: bigger until the link overflows. RISC-V: every KB comes off the µOS++ heap |
| `guest_max_tasks` | yes, 1 to 11 | mailbox task slots for guests on Core 1, allocated dynamically independent of the process slot; each costs 80 B of mailbox and a few words in `rv_sup` / `arm_sup`. A guest `exec` without a free task fails cleanly |
| `app_area_base`, `app_area_kb` | yes, inside the gap, at least 320 KB | the last 256 KB are the cached apps' globals (`Cache Data`, fixed); the first 256 KB hold only the fallback RAM loader, temporary streaming buffers and `sdbench`'s 64 KB block. Cached app files and streamed code are no longer bounded by this part (they stream from FAT into flash); a fallback app bigger than the largest free gap, or with no 4 KB gap left, is refused or loaded into the SRAM pool. Below `0x11080000` are the L2 tables, from `0x11100000` the library windows: configure refuses both |
| `app_area_align` | yes, 8 or more | must be at least the largest section alignment in the apps' code (8 for the unwind table); 32 is safe. Bigger wastes up to that much per app |
| `app_area_blocks` | yes | blocks in use at once: one per running app, one for a file while it loads, one for `sdbench`; keep at least `max_procs + 2`. When the table is full, `exec` loads into the SRAM pool instead |
| `lib_window_base` | **no** | `0x11100000`, right above the app area's gap; configure refuses any other value |
| `lib_window_kb` | yes, a multiple of 4 | the globals (`.data`, `.bss`) of all the libraries one app uses, after a 528-byte header (`lib_hdr_t`: their `__unix_sys`, constructor/destructor arrays and unwind ranges). Too small: `exec` fails with "loading its libraries: … too big for the slot …" (the library window of the app's process) |
| `lib_area_kb` | yes, a multiple of `lib_window_kb`, at most 4096 | number of dynamically allocated library windows = `lib_area_kb / lib_window_kb` (8 at default 512/64), used only by processes that actually link `.lib` files and freed at exit. Every KB comes off the PSRAM swap tier (`8 MB − 1 MB (L2 + app area) − lib_area_kb − psram_heap_root_kb − code_arena_kb − CODE_ARENA_META_KB`). The nominal swap string (`PSRAM_SWAP_MB_STR`) is generated by `cmake/os-config.cmake` from `TLB_PSRAM_SWAP_OFF` |
| `code_arena_kb` | yes, current JSON 512; 0 disables | executable code arena after the PSRAM heap/library area; each 4 KB of arena costs 4 KB of PSRAM swap plus its metadata block (a reserved 4 KB PSRAM staging slot + 16 bytes per page, rounded to 4 KB; active page-in staging is the 4 KB SRAM `s_code_stage`, so enabling the arena also shrinks the shared SRAM arena by 4 KB). Derived addresses are `CODE_ARENA_BASE`, `CODE_ARENA_STAGING_BASE`, `CODE_ARENA_DESC_BASE`. Physical placement and live-app admission are described in `code-vmem-smmu.md` §3.1.3/§3.1.3.1; the portable allocator/page state machine is in `tlb_smmu/code_vmem.c`, host-tested by `tests/code-vmem` (191 checks). When enabled, `codetest` and `code` probe the arena, and `UNIX_CODE_PAGED` native and guest apps (page-separated single-module layout, e.g. `tests/rp2350-unix-mixt/paged/`) execute from an arena span with persistent Flash page images + per-page CRC-32 manifests, SRAM staging, LRU eviction/refill, guest code-fault forwarding and PSRAM `Cache Data` globals (the older PSRAM-backed `paged_load` remains as the no-Flash fallback). General SCL arbitrary-layout loading, PSRAM/SD backings and libraries inside paged apps remain future work |
| `flash_base` | **no** | the hardware's XIP address |
| `flash_mb` | only to match the chip | 16 MB on this board. `free` and the flash writer (steps 3–5) use it; a value bigger than the chip would write past it. The build does not know the chip |
| `app_store_base`, `app_store_mb` | with care | must stay above the kernel image (the link checks it): the image ends at 2,165 KB (ARM, with the µOS++ export table) and 2,239 KB (RISC-V) with `--all` (58 apps and 34 libraries; `libc-riscv.lib` alone is 548 KB), and on the ARM root `rv_sup`'s flash part takes the 64 KB at `0x103F0000`, so the 4 MB base leaves room. The store is also the streaming target for code/exports and the source of library files; moving or shrinking it loses what is stored there: cached code is rebuilt at the next `exec`, data files are gone |

**What the file does not set.** These are fixed in the code and the
linker scripts, not in `os_config.json`: the PSRAM map (L2 tables
0–512 KB; the app area is 512 KB; the swap starts after the library windows
at 1.5 MB on RISC-V, or after the ARM 1 MB PSRAM heap at 2.5 MB on ARM, plus
`code_arena_kb` and its metadata when non-zero), the SRAM reserved for the guest supervisors and
the mailbox (`0x2007A000` / `0x2007C000` up; `rv_sup`'s flash part at `0x103F0000`), the clock and SD options
(`-D`, Section 6.5), and the app ABI.

**After a change:** build both roots (`cmake --build --preset arm`,
`--preset riscv`), which runs the three checks, then the boot self-test
(`./shell.sh --root arm --all`: 348 pass, 0 fail, 1 skipped with four paged fixtures at `code_arena_kb = 512`; `--root riscv`: 341–342 with four paged fixtures, **351 pass / 0 fail / 4 skipped** with all ten paged+overlay fixtures at 512; arena off (`0`): 321 pass / 0 fail / 4 skipped RISC-V, depending on flash-cache state) and `--test` on the board.

## 6.7 What a build leaves

| File | What |
|---|---|
| `build/<root>/*.elf` | the image to flash (`rp2350-unix-lite.elf` / `rp2350-unix-mixt-rv.elf`) |
| `build/<root>/*.map` | the linker map |
| `build/<root>/apps/*.ELF` | every built-in app |
| `build/<root>/apps/arm_sup.bin` / `rv_sup.bin` | the guest supervisor (a raw binary copied to Core 1's address; not an app) |
| `build/<root>/gen/seed_apps*.h` | the seed header |

`__FILE__` is relative to the project (`-fmacro-prefix-map`), so the flash
image is byte-identical whatever folder the project is in.

# 7. Flashing and running

## 7.1 `shell.sh`

```sh
./shell.sh --root arm --mux        # build + flash the ARM root, then the split-screen terminal
./shell.sh --root riscv --mux      # the same for the RISC-V root
./shell.sh --root arm              # plain terminal (full boot log)
./shell.sh --root riscv --pty      # Linux pseudo-terminals instead of split screen
./shell.sh --root arm --test       # build + flash (or reset), then the two board tests (Section 7.5)
./shell.sh --root arm --sdio       # SD over PIO0 4-bit SDIO (one USB power-cycle after SPI)
./shell.sh --root arm --spi        # SD over SPI1 (the default)
./shell.sh --root arm --flash      # flash even if the image did not change (else only an SWD reset)
./shell.sh --root arm --sd-mhz 25  # SD clock
./shell.sh --root arm --all        # with all apps on the SD card (default: none, Section 7.7)
./shell.sh --root arm --apps "hello-arm mat-arm" --app myapp-arm.elf   # some apps (Section 7.7)
./shell.sh --mux                   # attach to the running board, no build, no flash
./shell.sh --attach                # plain terminal on the running board
./shell.sh --test                  # the two board tests on the running board
./shell.sh --push FILE.elf         # copy a file to the SD card over UART0
./shell.sh --pull FILE [local]     # copy a file from the SD card to the PC
./shell.sh --cmd "ls"              # run one shell command, print the reply
./shell.sh --dev /dev/ttyACM1 ...  # serial port (default: /dev/serial/by-id/*XV-Link*)
```

## 7.2 What `./shell.sh --root <root>` does, in order

1. **Tools.** If `xpacks/.bin` lacks a compiler or OpenOCD, it runs
   `xpm install`. If OpenOCD is still missing, it stops.
2. **µOS++.** If `build/xpacks/@micro-os-plus/micro-os-plus-iii` is missing,
   it runs `scripts/clone-deps.sh` (clone + patches).
3. **Build:**
   `cmake --preset <root> -DSYS_KHZ=… -DSD_SPI_MHZ=… -DSD_PIO_SDIO=… -DINTERACTIVE_SHELL=ON -DAPPS=… -DEXTRA_APPS=…`,
   then `cmake --build --preset <root>`.
   **If the image is unchanged, the flash is skipped.** `shell.sh`
   keeps the root and a SHA-256 of the ELF it last flashed in
   `build/.flashed`. When the new build has the same root and the same
   hash, it prints `Image unchanged since the last flash ...: not flashing`,
   resets the board over SWD (the same rescue reset and `reset run`, without
   `program`), so it boots again and the boot self-test runs, and goes on
   to step 6. `--attach` builds nothing and does not reset: it joins the
   board as it runs. Every change that matters changes the ELF:
   sources, `--sdio` / `--sd-mhz`, `--all` / `--apps` / `--app`.
   `--flash` flashes anyway; use it when something else flashed the board
   since (`run.sh`, another tool, another copy of the project), because
   `build/.flashed` cannot know that. The file is written only after a
   verified flash.
4. **Rescue reset** with OpenOCD (`set RESCUE 1`). This brings the chip back
   to its boot ROM, whatever it was running, RISC-V included.
5. **Flash** with `xpacks/.bin/openocd`:
   - halt Core 0;
   - set `ARCHSEL = 0` (both cores Arm), and pulse the Core 1 reset;
   - `reset init`, then `program <ELF> verify`, then `reset run`.

   The boot ROM reads the image's `IMAGE_DEF` and starts it as Arm or as
   RISC-V. The result is judged by the `Verified OK` line, not by OpenOCD's
   exit code: after `reset run`, a RISC-V image takes the Arm debug port
   away, and OpenOCD then exits with 1 although the flash worked.
6. **Terminal.** It opens the serial port with `term.py`, `mux.py` (split
   screen) or `mux.py --pty`. These tools are in `tests/rp2350-unix-mixt/`.
   With `--test`, it runs the two board tests instead (Section 7.5).

## 7.3 After the flash

- **Boot self-test:** the board first runs its self-test, about 6 s, then
  prints `Interactive shell ready on UART0`. The number of checks depends on
  the apps in the image (Section 7.7):

  | Image | ARM root | RISC-V root |
  |---|---|---|
  | `--all` (58 apps + 34 libraries; `--test` implies it; add paged/overlay fixtures with `--app` when `code_arena_kb > 0`) | 348 with four paged fixtures at 512 (1 skipped; fewer at arena off) | 341–342 with four paged fixtures, **351** with all ten paged+overlay fixtures at 512 (3–4 skipped) or 321 at arena off (`code_arena_kb = 0`) (4 skipped: the PSRAM heap/fallback, which the RISC-V root doesn't have, and the flash-cache hit on the first boot) |
  | 20 built-in apps (`--apps all`) | 84, 31 skipped (expected) | 81, 27 skipped |
  | no apps (the default) | 20, 75 skipped | 17, 71 skipped |

  The last two rows were counted before steps 3–5 and the later flash
  features (the JEDEC id, code in SRAM, copy-on-write views, `lib ls` /
  `lib rm`), which added checks that always run and checks that need
  `--all` (`calc-arm.elf`, the `pc-prov-cons` libraries, `fmap-ISA.elf`,
  `insram-ISA.elf`, `big-ISA.elf`).

  Each app or library file adds one install check. Each of the 20 library
  test apps (10 per ISA, `docs/libraries.md`; on both roots, the other
  ISA's as guests) has 3 checks per run; `sa`, `sb`, `cb`, `shx` and `nl`
  run twice (the second time from what the first linked into flash), skipped when the app or one of its `.lib` files
  (a guest's math: `m-ISA.lib`) is not in the image. The 2 CPPDEMO checks and the 2 CPPEH
  checks are skipped when the `.ELF` file is not in the image; so are the
  4 UOSAPI checks of the ARM root (the app; the OS heap unchanged and no
  thread left after it), which the RISC-V root does not have; on the
  RISC-V root they run as ARM guests on Core 1, with `arm_sup`'s C++
  runtime. The 2 OPER checks (`spawn oper-arm.elf oper-riscv.elf`,
  one native and one guest) need both files. The microSD swap check needs a VMEM app to have run
  (the "3-app spawn" or "4-app mix" group); without one it is skipped.
- **Prompt:** with `--mux`, `mux.py` waits for the idle prompt, then switches
  the line to framed mode. The prompt shows the root: `rp2350-arm:/#` or
  `rp2350-riscv:/#`.
- **Running the two solvers together**, each in its own window:

```
rp2350-arm:/# spawn mat-arm.elf mat-riscv.elf
rp2350-arm:/# wait
```

  One solver runs natively. The other runs as a guest on Core 1, which
  switches ISA for it.
- **`wait`** blocks until every running app has finished. It reaps each one
  with a `done [pid=… cpus=… asid=…] NAME (exit 0x…)` line. Ctrl-C asks
  every app to stop: the apps that check `should_stop()` end, and `wait`
  reaps them. Without `wait`, finished apps are reaped later by `ps`,
  `free`, or the next `exec` / `spawn`.
  - **Input is lost meanwhile:** while `wait` runs, it reads the UART
    directly to catch Ctrl-C, so keyboard input to an app window is lost.
- **Close other terminals first:** close any other program that has the
  serial port open before `--mux` or `--pty`. Two readers split the bytes
  between them.

## 7.4 A new app without reflashing

`docs/new_app.md` (and `.pdf`) goes through it step by step: the rules for
apps, building on its own with `make`, checking the binary, the three ways
onto the SD card, and running it. It uses three example apps in
`tests/rp2350-unix-mixt/`: OPER (`oper/`, the smallest, C++), TPC (`tpc/`,
two threads) and TPC-SPLIT (`tpc-split/`, two apps over shared memory).
A fourth one, CALC (`calc/`, ARM only, FPU sum over 8 MB of virtual memory),
has a Makefile of the same kind.
**Apps are `.ELF` files:** a relocatable ELF object (`gcc ... -r`),
loaded by SCL's `scl::reloc` in the OS. A C app is a normal program,
`int main (int argc, char** argv)` with `printf`, `mmap`, `getpid`, ...
from **libunix** (`tests/rp2350-unix-lite/libunix/`, `new_app.md` §4);
`exec myapp-arm.elf a b c` passes the arguments. A C++ app may also use global
objects with constructors and destructors, `new` / `delete`, virtual
functions, exceptions and RTTI: CPPDEMO (`cppdemo/`) and CPPEH (`cppeh/`),
in `new_app.md` §12. They are ARM apps and run on both roots (natively on
the ARM root, as guests on the RISC-V root). The design is in
`docs/cpp_apps_design.md`, the four ARM/RISC-V cases and the limits in
`docs/elf_combinations.md`. On the ARM root a native app may also use
µOS++ itself: threads, mutexes, semaphores, queues, timers, its C API.
UOSAPI (`uosapi/`) is the example; it is built with `ARM_UOS_APP_FLAGS`
from `elf-app.mk`. The threads it creates belong to its process, and
what it leaves is cleaned up when it ends (`docs/psram_flash_apps_design.md`,
"The µOS++ API for apps"). The same C source also builds as a RISC-V
`.ELF` (`oper-riscv.elf`, ...): `tests/rp2350-unix-mixt/elf-app.mk` holds
the flags of both ISAs.
In short:

1. Build the `.ELF` on its own: copy `tests/rp2350-unix-mixt/calc/` (source +
   `Makefile`) and run `make` there.
2. Copy it to the board with `./shell.sh --push myapp-arm.elf` (Section 7.6).
3. Run `exec myapp-arm.elf` (with arguments if you like) or `spawn myapp-arm.elf`
   in the shell.

To put the app into the firmware instead, so it is on the card after every
boot: `./shell.sh --root arm --app myapp-arm.elf` (Section 7.7). To make it a
built-in app compiled from source, add its source to `BUILTIN_APPS` in
`cmake/guest-apps.cmake`. `main.cpp` needs no change.

## 7.5 Board tests: `--test`

```sh
./shell.sh --root arm --test       # build + flash the ARM root, then test it
./shell.sh --root riscv --test     # the same for the RISC-V root
./shell.sh --test                  # test the board that is already running
```

`--test` runs two automated tests over the serial line, one after the other.
The result is printed as `[PASS]` / `[FAIL]` lines per check, then a summary.
`shell.sh` exits with 0 only if both pass.

| Order | Test | What it checks |
|---|---|---|
| 1 | `mux.py --test` | It waits for the idle prompt (after a flash or a reset, the boot self-test runs first), then switches to framed mode (`mux on`). It checks that `exec` of the two-thread app returns at once, that `ps` and `kill` work (`cpus=0+1`), and that three apps at once (`spawn hello-arm.elf vmem-arm.elf <smp>`) each open and close a window. It also checks the cross-ISA shared-memory ring of `prod-arm.elf` / `cons-arm.elf` on `ipc0`, and `shm rm`. It checks that the headless `quiet-arm.elf` opens no window and writes `/XXX.TXT`, then the keyboard input of a window (`case-arm.elf`), and that `free` shows all frames free (`N/N`: 97/97 on ARM, 86/86 on RISC-V) and 0 SD errors. At the end it switches back with `mux off`. |
| 2 | `test-shell.py` | Plain mode. It checks the shell commands: `help`, `uname`, `echo`, `ls`, then `write` / `cat` / `rm` on FAT32. Then the apps: `exec hello-arm.elf` and `wait` (exit `0x100` + ASID, `/HELLO.LOG`), `kill <smp>` (both cores), `spawn prod-arm.elf cons-arm.elf` with `shm` and `kill`, three apps with `kill all`. It also runs the portable C++ ARM-producer / RISC-V-consumer shared-memory loop example (`shm_cpp_prod-arm.elf` + `shm_cpp_cons-riscv.elf`, exits on `'x'` or `kill`) and its short-timeout reply, then `vtest` (16 MiB `new[]` / `delete[]` + 16 MiB `.vram_bss`), `ps`, `free`, an unknown command, and line editing (backspace, Left arrow, Up-arrow history). It also runs the 14 shared-library/multi-library test apps (`sa`, `sb`, `sh`, `cb`, `shx`, `myl`, `pc` for both ISAs) and spawns two different apps concurrently (`cb` + `shx`) on the same fixed-VA `shc` entry for both ISAs; `--mat` additionally runs `mat-arm.elf`, `mat-riscv.elf` and the native-root `smp_mat_cpp_*.elf` solver (slow). |

Both tests use the ARM apps `hello-arm vmem-arm prod-arm cons-arm quiet-arm case-arm`, and the
two-thread app `<smp>` native to the root: `smp-arm.elf` on the ARM root,
`smp-riscv.elf` on the RISC-V root (a guest on Core 1 gets no threads). The
scripts choose it from the prompt. With `--root`, `--test` therefore
implies `--all` (Section 7.7). Without
`--root`, those apps must already be on the card.

`mux.py --test` runs first because it waits for the end of the boot, and it
leaves the shell in plain mode, which is what `test-shell.py` expects. Like
`--mux`, the tests need the serial port for themselves: close any other
terminal first. Each script can also be run alone:

```sh
tests/rp2350-unix-mixt/mux.py --test /dev/ttyACM0
tests/rp2350-unix-mixt/test-shell.py /dev/ttyACM0
```

### Hardware test quick route (full suite with paged fixtures)

Prerequisites: the Waveshare RP2350-PiZero board connected over CMSIS-DAP/SWD
and its USB serial port, the microSD card inserted, and no other program
holding the serial port. The scripts auto-detect the serial device; if needed
pass `DEV=/dev/ttyACM0` (or your `ttyACM*`).

Check the configuration first. The tree's `os_config.json` currently sets
`code_arena_kb = 512` for full code-VMEM, paged-app and overlay coverage
(`0` disables paging); verify it before flashing:

```sh
grep -A2 '"code_arena_kb"' os_config.json   # should show 512 for paged tests
make -C tests/rp2350-unix-mixt/paged all    # paged + overlay fixture ELFs
```

Host gates (no board needed):

```sh
make -C tests/code-vmem test              # 191 checks, 0 failed
make -C tests/rp2350-unix-mixt/host test  # 42 passed, 0 failed
```

Build, flash/reset, and run both board suites (`--root ... --test` implies
`--all`; all ten `--app` files add the four native/guest paged fixtures and
the six overlay window fixtures so the shell suite reports 54/54):

```sh
PAGED="$(pwd)/tests/rp2350-unix-mixt/paged"

# ARM root:
./shell.sh --root arm --test \
  --app "$PAGED/paged-arm.elf" --app "$PAGED/paged-riscv.elf" \
  --app "$PAGED/paged-main-arm.elf" --app "$PAGED/paged-main-riscv.elf" \
  --app "$PAGED/paged-overlay-arm.elf" --app "$PAGED/paged-overlay-riscv.elf" \
  --app "$PAGED/paged-ovl-a-arm.elf" --app "$PAGED/paged-ovl-b-arm.elf" \
  --app "$PAGED/paged-ovl-a-riscv.elf" --app "$PAGED/paged-ovl-b-riscv.elf"

# RISC-V root:
./shell.sh --root riscv --test \
  --app "$PAGED/paged-arm.elf" --app "$PAGED/paged-riscv.elf" \
  --app "$PAGED/paged-main-arm.elf" --app "$PAGED/paged-main-riscv.elf" \
  --app "$PAGED/paged-overlay-arm.elf" --app "$PAGED/paged-overlay-riscv.elf" \
  --app "$PAGED/paged-ovl-a-arm.elf" --app "$PAGED/paged-ovl-b-arm.elf" \
  --app "$PAGED/paged-ovl-a-riscv.elf" --app "$PAGED/paged-ovl-b-riscv.elf"
```

If the serial device is not auto-detected:

```sh
DEV=/dev/ttyACM0 ./shell.sh --root arm --test --app ...
```

Force a reflash when the built image matches the last flashed one:

```sh
./shell.sh --root arm --flash --test --app ...
```

Expected results with `code_arena_kb = 512` and all ten paged/overlay
fixtures seeded:

- boot self-test includes paged + overlay checks; the all-ten RISC-V run
  on the PSRAM board reported **351 pass / 0 fail / 4 skipped** (with only
  the four base paged fixtures it was ARM 348 pass / 0 fail / 1 skipped and
  RISC-V 341–342 pass / 0 fail / 3–4 skipped; skip counts vary with
  flash-cache state);
- `mux.py --test`: **19/19**; `test-shell.py`: **54/54** with all ten
  paged/overlay fixtures (**52/52** with the four paged fixtures only);
- final line: `==> --test: both tests PASS`.

The detailed overlay-test description and manual commands are in
[`docs/code_vmem_plain_english.md`](docs/code_vmem_plain_english.md).

### Overlay-specific tests and coverage

The overlay support has dedicated tests at four levels; the same fixture
sources and checks are used on the no-PSRAM and PSRAM projects.

- **Core unit test** (`tests/code-vmem/test_code_vmem.c`,
  `test_overlay_remap()`): allocates an 8-page span with an overlay window,
  remaps window pages 4..7 to a new backing, verifies main fixed/RX pages
  stay resident across the remap, verifies window pages start as trap stubs
  and fault in with the new bytes, swaps a second overlay under an eviction
  limit and checks previously resident overlay pages become trap stubs
  again, rejects invalid remaps (too many used pages, window past span end,
  unknown ISA/owner), frees the span and verifies every page returns to the
  free pool.
- **A/B/A fixture** (`tests/rp2350-unix-mixt/paged/overlay_main.c`,
  `overlay_a.c`, `overlay_b.c`): the base app reserves 5 pages + an 8-page
  overlay window (13 pages). Two 8-page read-only overlay images (six
  page-aligned helpers + `overlay_entry` + one aligned `.rodata` tag
  `OVLA`/`OVLB`) link for the same window address. The base checks its own
  functions, loads A, checks its result, switches to B at the same address
  and checks its result, reloads cached A and checks it again, verifies
  the combined base+A+B+A result and prints `PAGED OVERLAY OK`; distinct
  error codes identify each failing step. The fixture is 21 logical pages
  (5 + 8 + 8).
- **Boot/runtime self-test:** runs the native overlay app A/B/A, runs it a
  second time for cached overlay reuse, checks the arena is left with all
  pages free / 0 resident / 0 stubbed after exit, runs the guest overlay
  app and guest overlay images through `RV_RPC_OVERLAY_LOAD`, and runs
  `flash check` to verify paged and overlay Flash entries and their per-page
  CRC manifests.
- **Shell test:** `test-shell.py` runs `paged-overlay-arm.elf` and
  `paged-overlay-riscv.elf` and requires `PAGED OVERLAY OK`; with all ten
  paged/overlay fixtures seeded it reports 54/54 (52/52 with only the four
  base paged fixtures).

Not yet covered by dedicated automated negative/fault-injection tests:
deliberately corrupting an overlay Flash page CRC, requesting an overlay
with the wrong ISA / missing `UNIX_CODE_OVERLAY` / writable data / a
too-small window, running `exec` directly on an overlay ELF, or using a
pointer into the previous overlay after a switch (invalid by design; the
unit test checks old pages become trap stubs). Those runtime diagnostics
exist, but are currently covered by code review rather than separate
failing-board tests.

#### Running the overlay tests (PSRAM)

From `/home/dan/Downloads/cortex-m33/mmu/micro-os-tlb-smmu-code-reloc-dyn`:

```sh
cd /home/dan/Downloads/cortex-m33/mmu/micro-os-tlb-smmu-code-reloc-dyn
grep -A2 '"code_arena_kb"' os_config.json   # should show 512 for paged tests
make -C tests/code-vmem test                 # 191 checks, 0 failed
make -C tests/rp2350-unix-mixt/host test     # 42 passed, 0 failed
make -C tests/rp2350-unix-mixt/paged all
```

Then run the ten-`--app` ARM and RISC-V commands shown above (or
`./shell.sh --test --dev /dev/ttyACM0` on a board already running the
fixture-seeded image). Expected: both overlay fixtures print
`PAGED OVERLAY OK`, `mux.py --test` 19/19, `test-shell.py` 54/54, and
`==> --test: both tests PASS`; the all-ten RISC-V boot self-test reported
351 pass / 0 fail / 4 skipped. Manual overlay check: `exec paged-overlay-arm.elf`,
`wait`, `exec paged-overlay-riscv.elf`, `wait`, `free`, `flash check`.

The first boot after a fresh image can take about 1–2.5 minutes while the
flash cache fills; later boots with the same build are fast. If the scripts
time out before the prompt, wait for `Interactive shell ready on UART0` and
then attach without rebuilding/flashing:

```sh
./shell.sh --test          # run both board suites on the board that is running
./shell.sh --attach        # interactive shell prompt
./shell.sh --mux           # split-screen TUI / mux test mode
```

Manual checks from the interactive shell (or with `./shell.sh --cmd "..."`):

```text
codetest
code info
code stats
free
exec paged-arm.elf
wait
exec paged-main-arm.elf
wait
exec paged-overlay-arm.elf
wait
exec paged-overlay-riscv.elf
wait
flash check
```

Expected: `codetest` prints
`page-in=OK value=42 loads=1 faults=1 free=OK`; the paged fixtures print
`PAGED OK` / `PAGED MAIN OK`; the overlay fixtures print
`PAGED OVERLAY OK` (base app reserves 5 base + 8 overlay-window pages and
switches overlay A, B, then cached A at the same window address); `free`
shows the arena clean after exit; `flash check` verifies the page CRCs and
reports `OK`. `codetest` and `code ...` compile/print a disabled message
when `code_arena_kb = 0`. See §7.5.1 for the detailed paged-fixture
expectations and arena-off check.

### 7.5.1 Testing the opt-in code-VMEM arena and paged apps (`code_arena_kb`)

The current `os_config.json` sets `code_arena_kb = 512` (128 pages), so the
executable code arena and the `UNIX_CODE_PAGED`/`UNIX_CODE_OVERLAY` paths are
enabled in the tree. Setting it to `0` disables the arena/runtime and restores
the arena-off swap/SRAM baselines. Close any other program using the serial
port first.

From the project folder:

```sh
cd /home/dan/Downloads/cortex-m33/mmu/micro-os-tlb-smmu-code-reloc-dyn

# Verify the arena setting (should be 512; edit os_config.json if you want 0):
grep -A2 '"code_arena_kb"' os_config.json
```

Check the value if unsure:

```sh
grep -A2 '"code_arena_kb"' os_config.json
```

This reserves the 512 KB arena plus its metadata (the derived 4 KB PSRAM
staging slot and 16 B/page descriptor table; active page-in staging is a
4 KB SRAM buffer), so the PSRAM swap tier becomes **5.0 MB on ARM** and
**6.0 MB on RISC-V** (instead of 5.5 / 6.5 MB with `code_arena_kb = 0`), and the
shared SRAM arena loses 4 KB: `free` shows ARM 384 KB (96/96 frames, process
pool 320 KB) and RISC-V 340 KB (85/85 frames, pool 276 KB).

**Host tests (no board needed):**

```sh
make -C tests/code-vmem test
# code-vmem host test: 191 checks, 0 failed

make -C tests/rp2350-unix-mixt/host test
# Host tests: 42 passed, 0 failed
```

**Build the paged fixtures** (both roots, no board needed):

```sh
make -C tests/rp2350-unix-mixt/paged all
# paged-arm.elf, paged-riscv.elf
# paged-main-arm.elf, paged-main-riscv.elf
```

`paged.c` defines `app_entry` directly (10 pages: 9 RX pages `page0`..`page7`
plus `app_entry`, 1 fixed `.rodata`/`.unix_needs` page). `paged_main.c` is a
normal libunix `main(argc, argv)`/crt0/printf/string app (ARM 20 pages / 19
RX, RISC-V 28 pages / 27 RX, 1 fixed page; an optional `wait` argument makes
it print `PAGED WAIT` and sleep until killed), built with locally compiled
page-aligned libunix objects: `-O2 -falign-functions=4096
-ffunction-sections` (GCC ignores `-falign-functions` at `-Os`),
`-Wl,--gc-sections -Wl,-u,app_entry` to drop unused libunix/libgcc functions,
`.text : SUBALIGN(4096)` and a kept `.rodata.paged_align` section in
`app_elf_paged.ld` so every retained function (including libgcc helpers) and
the output `.rodata` starts on a 4 KB boundary. Both fixtures satisfy the
loader's single-module, executable-before-fixed, page-separated layout rule;
the paged loader rejects layouts it cannot classify.

**ARM root full board test with the four base paged fixtures:**

```sh
P="$(pwd)/tests/rp2350-unix-mixt/paged"
./shell.sh --root arm --test \
  --app "$P/paged-arm.elf" --app "$P/paged-riscv.elf" \
  --app "$P/paged-main-arm.elf" --app "$P/paged-main-riscv.elf"
```

Expected at the end:

```text
=== Dynamic PTY + Kill + SHM Test Summary: 19 pass / 0 fail ===
RESULT: PASS
...
=== Shell Test Summary: 52 pass / 0 fail ===
RESULT: PASS
==> --test: both tests PASS
```

**RISC-V root full board test with the four base paged fixtures:**

```sh
P="$(pwd)/tests/rp2350-unix-mixt/paged"
./shell.sh --root riscv --test \
  --app "$P/paged-arm.elf" --app "$P/paged-riscv.elf" \
  --app "$P/paged-main-arm.elf" --app "$P/paged-main-riscv.elf"
```

Expected likewise `19 pass / 0 fail`, `52 pass / 0 fail`,
`--test: both tests PASS`. With `code_arena_kb = 512`, the cold `--all`
boot self-test reported:

```text
ARM:    Totals: checks 348 pass / 0 fail / 1 skipped | ... | frames 96/96 free
RISC-V: Totals: checks 341 pass / 0 fail / 4 skipped | ... | frames 85/85 free
RESULT: PASS
```

(The skip count can vary by 1 with flash-cache state; with four paged
fixtures RISC-V reports 341–342 pass, while the all-ten paged+overlay run
reported **351 pass / 0 fail / 4 skipped**. With `code_arena_kb = 0` (arena
off) RISC-V reports 321 pass / 0 fail / 4 skipped; the extra checks at 512
cover `codetest` and the paged/overlay fixtures. Both roots spawn 12
concurrent apps in the `--all` self-test.)

The RISC-V first boot after a fresh image is slow (about 1–2.5 minutes)
because it fills the flash apps/libraries cache; later boots with the same
build are fast. If `mux.py`/`test-shell.py` time out before the prompt
appears, wait until the serial log shows:

```text
Interactive shell ready on UART0 (115200 8N1). Type 'help'.
```

Then attach and run the tests without reflashing:

```sh
./shell.sh --test        # no --root: attaches to the running board
```

**Paged fixture checks on the board** (after a `--test` run or any image
with the fixtures seeded):

```sh
./shell.sh --cmd "codetest"
# codetest: page-in=OK value=42 loads=1 faults=1 free=OK

./shell.sh --cmd "exec paged-arm.elf"    # or paged-riscv.elf on the RISC-V root
./shell.sh --cmd "wait"
./shell.sh --cmd "free"
```

Expected paged fixture behaviour:

- First `exec` of a fixture prints `paging <file> in flash (<N> pages, <RX>
  RX, <N> overlay-window pages, 1 KB globals)` and stream-links it directly from FAT into a Flash
  `FK_APP` extent (`dyn-share-objhdr-v5`) with a per-page CRC-32 manifest;
  later `exec`s reuse that persistent cached entry (no `paging` line), also
  after a reboot with the same build (stale entries from another build/root
  are dropped at boot). If the cached arena `code_base` span is busy, a new
  extent/span is linked; without Flash, `paged_load()` remains the PSRAM-
  backed fallback. Native and guest apps of both ISAs use the same path;
  `RV_RPC_CODE_FAULT` forwards guest traps to Core 0.
- `paged-*.elf` prints `PAGED OK` and adds **9** faults/loads per run;
  `paged-main-*.elf` prints `PAGED MAIN OK` and adds executed RX-page
  faults/loads per run (19 RX pages on ARM, 27 on RISC-V; only executed RX
  pages fault; the fixed page stays resident/pinned).
- `free` after exit shows `Code Arena` used `0 KB`, `resident=0 stubbed=0`
  and the arena at 512 KB; `flash check` verifies all page CRCs and reports
  `OK`. `code limit 4`, `code evict <pid> [page]` (done by the app at its next
  system call or guest RPC), `code stats/info/reset`
  exercise LRU eviction/refill and diagnostics; `code_vmem_fault` retries
  BUSY rather than reporting an app fault.
- The persistent Flash entry keeps its PSRAM `Cache Data` globals block and
  `code_base` span; `elf_release` frees the live span/backing map/library
  window/process descriptor on exit or kill. `flash_obj_hdr` CRC checks,
  `code_vmem_can_evict` pinning and the global code lock provide integrity
  and multi-core safety.

**Check the disabled mode (optional):** set `code_arena_kb` to `0` in
`os_config.json`, rebuild/flash as desired (e.g. `./shell.sh --root arm
--test`), then:

```sh
./shell.sh --cmd "codetest"
# codetest: code arena disabled (set code_arena_kb > 0 in os_config.json)
```

Restore `512` in `os_config.json` and rebuild to return to the paged/overlay
arena.

**What the 20–21 December 2026 board runs covered:**
- With `code_arena_kb = 512` and all ten paged/overlay fixtures seeded, both
  ARM and RISC-V roots passed `--test` (19/19 mux, **54/54** shell tests);
  the RISC-V `--all` boot self-test passed **351 pass / 0 fail / 4 skipped**,
  including both native and guest overlay fixtures (`PAGED OVERLAY OK`),
  cached reload, LRU eviction/refill, kill/arena-full cleanup and `flash
  check` CRC verification.
- With only the four paged fixtures seeded at 512 KB, the ARM `--all` boot
  self-test passed **348 / 0 fail / 1 skipped**, RISC-V passed **341–342 /
  0 fail / 3–4 skipped** (12 concurrent apps in the dynamic-admission step
  on both roots), and both roots passed `--test` (19/19 mux, 52/52 shell).
- With `code_arena_kb = 0` (arena off), RISC-V `--all` boot passed 321 / 0
  fail / 4 skipped. Host gates: `tests/code-vmem` 191/191 (including overlay
  remap), `tests/rp2350-unix-mixt/host` 42/42. Existing protections
remain: per-core ARM `SHCSR.USGFAULTENA` (bit 18) in `tlb_mpu_install`,
the guest VRAM trap-window MPU/PMP (non-executable/trapped VRAM; code stays
in physical PSRAM, never VRAM), and the RISC-V shell/main-thread stack
raised to 12 KB for the streamed link/self-test call chain. Future work:
arbitrary-layout SCL page-aware loading, PSRAM/SD code backings and `.lib`
modules inside paged apps; privileged apps remain able to write physical
SRAM/PSRAM (no hardware per-app W^X on the native root).

## 7.6 Files without reflashing

```sh
./shell.sh --push myapp-arm.elf [NAME]   # PC -> SD card (FAT32)
./shell.sh --pull NAME [local]       # SD card -> PC
./shell.sh --cmd "ls"                # one shell command, print the reply
```

`xfer.py` (in `tests/rp2350-unix-mixt/`) uses two shell commands of the
board:
- **push:** `rx NAME SIZE`. It sends the file in 64-byte chunks, each with a
  CRC32 and ACK/NAK retry. The board checks a CRC32 of the whole file before
  it writes it to FAT32.
- **pull:** `tx NAME`, the same way back.
- **cmd:** runs one shell command and prints the reply.

The OS keeps running meanwhile: a pushed app can be run with `exec` at once.

There are three ways to get a file onto the board:

| Way | Reflash? | Notes |
|---|---|---|
| `xfer.py push` (`./shell.sh --push FILE [NAME]`) | no | over the serial line; the card stays in the board; at most the largest free block of the board's SRAM pool per file (`rx` borrows it; `xfer.py` stops above 216 KB = 221,184 B, the smaller root's configured pool) |
| SD card in a PC card reader | no | partition 1 is ordinary FAT32: copy the files, put the card back, reset the board; no size limit |
| built into the firmware (`./shell.sh --root … --app FILE`, Section 7.7) | yes | the way `hello-arm.elf` … `mat-riscv.elf` get there |

Rules for files on the card:

- **Long names.** The board's FAT32 code reads and writes long names (up
  to 63 characters) in the root folder; a name matches in any case, and a
  file can also be named by its 8.3 short name (`HELLO-~1.ELF`). Apps are
  `name-arm.elf` / `name-riscv.elf`, libraries `name-arm.lib` /
  `name-riscv.lib` (`docs/libraries.md`). Wildcards in `rm` match the long
  name and are case-insensitive: `rm *.ELF` also removes `hello-arm.elf`.
- **Not the names of apps built into the image.** At every boot `main.cpp`
  writes the apps built into the image (`--all`, `--apps`, `--app`) again,
  without checking first. A file with one of those names is replaced at the
  next boot. Other names stay, whichever way they got there. By default the
  image has no apps, so nothing is replaced.
- **Partition 2 is swap.** It is the 1 GB swap area, not a file system: do
  not format or write it from the PC.
- **One program on the serial port.** `xfer.py` needs the port for itself
  and the board in plain mode: quit `--mux` / `--pty` first.

## 7.7 Choosing the apps on the SD card: `--all`, `--apps`, `--app`

**By default, `shell.sh` puts no app on the SD card.** An app gets there
only when you ask for it: with `--push` (copied once over the serial line,
no reflash, Section 7.6), or with one of these options at flash time. They
build the apps into the image, and `main.cpp` writes them at every boot:

```sh
./shell.sh --root arm                                   # no app
./shell.sh --root arm --all                             # all files (92: 58 .elf + 34 .lib)
./shell.sh --root arm --apps "hello-arm mat-arm mat-riscv"     # only these 3 built-in apps
./shell.sh --root riscv --app ../myapp-arm.elf              # only your app
./shell.sh --root arm --apps "hello-arm hello-riscv" --app ~/x/a-arm.elf --app ~/x/b-arm.elf
```

- **`--all`**: all apps. These are the 20 built-in apps, plus the
  standalone examples CALC (`calc-arm.elf`), OPER (`oper-arm.elf`, `oper-riscv.elf`),
  TPC (`tpc-arm.elf`, `tpc-riscv.elf`) and TPC-SPLIT (`tsnd-arm.elf`, `trcv-arm.elf`,
  `tsnd-riscv.elf`, `trcv-riscv.elf`), and the C++ apps CPPDEMO and CPPEH
  (`cppdemo-arm.elf`, `cppeh-arm.elf`: native on the ARM root, guests with `arm_sup`'s C++ runtime on the RISC-V root), `uosapi-arm.elf` (the µOS++ API: ARM root only; on the RISC-V root it is installed but refused at `exec`), FMAP (`fmap-arm.elf`, `fmap-riscv.elf`: the flash data file calls), INSRAM (`insram-arm.elf`, `insram-riscv.elf`: `UNIX_CODE_IN_SRAM`), and BIG (`big-arm.elf`, `big-riscv.elf`: a big app): 38 apps in all, plus the 20 library test apps and 34 `.lib` fixtures. `shell.sh`
  runs `make` in `tests/rp2350-unix-mixt/calc/`, `oper/`, `tpc/`,
  `tpc-split/`, `cppdemo/`, `cppeh/`, `uosapi/`, `fmap/`, `insram/` and `big/` first, then adds their `.ELF` files as with `--app`. The optional `huge/` fixture (>300 KB code, >500 KB file) is built with `make -C tests/rp2350-unix-mixt/huge` and added with `--app`; it is not in `--all`. Combined with `--app`, a file of the
  same name is refused as given twice.
- **`--test` with `--root` implies `--all`**: the board tests run the
  built-in apps. `--test` without `--root` builds nothing; it tests the
  running board as it is.
- **`--apps "LIST"`** (CMake `APPS`): names of built-in apps, separated by
  spaces or commas. Case and the `.elf` extension do not matter. `all` means all 20, and
  `none` (the `shell.sh` default) means none. The names are
  `hello-arm vmem-arm smp-arm prod-arm cons-arm quiet-arm case-arm` (ARM),
  `hello-riscv prod-riscv cons-riscv case-riscv vmem-riscv smp-riscv quiet-riscv` (RISC-V) and
  `mat-arm mat-riscv`, `smp_mat_cpp_arm smp_mat_cpp_rv` (the solvers) and
  `shm_cpp_prod-arm shm_cpp_cons-riscv` (the C++ shared-memory pair). An unknown name stops the configure step,
  which then lists the known names.
- **`--app FILE`** (CMake `EXTRA_APPS`, a `;` list of absolute paths; can be
  repeated): a prebuilt app or library, written to the card under its file
  name. A relative path is taken from the folder `shell.sh` is called
  from. The name is at most 63 characters of letters, digits, `-` and `_`,
  with one dot (`myapp-arm.elf`), and must not be one of
  the chosen built-in apps or `README.TXT`, and the file must be 1 byte to
  the app store size (12 MB; the kernel image must stay below the store).
  Without PSRAM or the flash cache a fallback app is still read into the
  pool's largest free block. Otherwise the build stops with a message. The build doesn't check
  the app itself: `exec` does (an ARM or RISC-V ELF relocatable object).
- **Only the chosen apps are compiled** and put in flash. The boot log
  lists them under `Installed apps (N):` (`N = 0` by default).
- **They are rewritten at every boot.** Building without them does not
  delete anything: files already on the card (from an earlier `--all` or
  `--push`) stay until you `rm` them. `rm` takes several names and the
  wildcards `*` and `?` (e.g. `rm *.LOG`). The apps built
  into the image come back at the next boot, as they are written at every
  boot.
- **`README.TXT`** (a one-line banner) is still written by `main.cpp` at
  every boot. It is not an app.
- **The boot self-test** runs a group of checks only if all the apps it uses
  are in the image. Otherwise it prints `[SKIP] <group>: <APP> not in the
  image (N checks)`. The summary line is `checks P pass / F fail / S
  skipped`, and `RESULT: PASS` means no check failed. By default (no app),
  most app checks are skipped; with `--all`, none is.
- `shell.sh` always passes `-DAPPS=... -DEXTRA_APPS=...` (`none` and empty
  by default), so a list from an earlier build does not stay in the CMake
  cache. When you call `cmake --preset` yourself, the CMake default is
  `APPS=all`, and the cached value stays until you give a new one.

## 7.8 Limits of streamed loading

Streaming removes the 256 KB code-staging limit for cached apps, but not
every limit:

- **SCL patch 0007 limits:** `MAX_SECTIONS = 64`, `MAX_SET = 16` (app + at
  most 15 libraries); code must stream into one contiguous final range in
  ascending run-address order (the sorted `.ARM.exidx` is appended at its
  end; no scatter/back-patch); the caller supplies relocation `scratch`
  (≥32 B), `exidx` scratch (8 B per entry, 4-byte aligned) and RAM for
  writable data. The loader is freestanding (no heap), applies only
  supported non-PIC ARM/RISC-V relocations (no GOT/TLS), and does not
  register unwind tables, run constructors or commit/roll back store
  metadata. Sources are random-access `byte_source`s (FAT with one sector
  cache, or a flash-XIP memory view) and must stay valid for later
  symbol/section queries. Loads are serialized.
- **Fallback still needs RAM:** cache-off/failed loads (and no-PSRAM
  builds) still read the whole file into the PSRAM app-area gap or the
  SRAM pool's largest free block.
- **RAM still needed:** globals, heap, stacks, FAT cache, SCL sink/scratch
  and exidx workspace still consume SRAM/PSRAM. Current defaults
  (`code_arena_kb = 512`): SRAM arena 384/340 KB (96/85 frames; 388/344 KB
  with arena off), pool max 324/280 KB (64 KB TLB floor), first 256 KB of the
  app area shared by fallback code/temp workspace, fixed 256 KB `Cache
  Data`, up to 8 dynamically allocated 64 KB library windows
  (`lib_area_kb / lib_window_kb`; 8 by default), OS-decided process
  admission up to `MAX_PROC_SLOTS = 16` (`max_procs = 0` default; guest
  mailbox max 11, 8 app terminals).
- **Store and seeding limits:** 12 MB app store shared by code, data files
  and scratch; 256 × 64 B slots per 16 KB directory copy including the
  superblock (255 usable entries; two copies), 4 KB extents; at
  most 48 cached app entries in PSRAM; one flash instance of an app at a
  time; seeded `.lib` ≤ 1 MB; seeded app ≤ 12 MB (kernel must fit below
  the store); `xfer.py --push` ≤ 216 KB (221,184 B), and a free pool block
  may be smaller.
- **Flash/code costs:** cache misses erase/program flash and park Core 1
  per XIP-off sector (up to ~81 ms erase; typed UART can be lost); cached
  code runs XIP from flash (slower on XIP-cache miss than SRAM) and cannot
  run from VRAM.
- **Validation:** reduced `huge` fixtures passed host and ARM board tests; the
  RISC-V board was confirmed working with the final streaming fix (user report),
  with a slow boot self-test/full test run.

# 8. Folder layout

```
package.json                pinned xPack tools  ->  xpacks/.bin  (xpm install)
CMakeLists.txt              options, µOS++ packages, the OS image
CMakePresets.json           presets arm / riscv  ->  build/arm, build/riscv
cmake/toolchains/           arm-none-eabi-gcc.cmake, riscv-none-elf-gcc.cmake (from the µOS++ tests)
cmake/board-rp2350-*.cmake  micro-os-plus::board of each root
cmake/guest-apps.cmake      apps, solvers, rv_sup / arm_sup, seed header
cmake/seed-apps.py          writes seed_apps*.h
cmake/os-config.cmake       os_config.json -> gen/os_config.h (Section 6.6)
os_config.json              the OS constants: processes, SRAM pool, stacks, frames, app area, flash
scripts/clone-deps.sh       clone + patch procedure (µOS++ and SCL)
scripts/format-sdcard.sh    prepares the SD card (FAT32 + 1 GB swap)
patches/micro-os-plus-iii/  the six µOS++ patches (kernel, PSRAM, multicore)
patches/SCL-shared-new/     the SCL patches (reloc: load_no_init, module::used, RISC-V,
                            split code/data areas, module sets, ext_first,
                            streamed measure/load_split_set_stream_no_init)
patches/elf32_read_parse-new/  the common-elf-reader patch (THM_JUMP24)
tlb_smmu/                   libtlb_smmu (include/, src/, CMakeLists.txt) plus
                            code_vmem.c (portable executable-code arena core)
tests/code-vmem/            host test of the code-arena core (make test, 191 checks)
tests/rp2350-unix-lite/     main.cpp (the OS, both roots), fat32, unix_abi.h, unix.ld,
                            libunix/, apps/ (app_elf.ld), apps_rv/, rv_sup/
tests/rp2350-unix-mixt/     elf-app.mk, arm_sup/, shared/, solver/, shm_cpp/, calc/, oper/, tpc/, tpc-split/, cppdemo/, cppeh/,
                            uosapi/, fmap/, insram/, big/, huge/, paged/ (UNIX_CODE_PAGED fixtures), libs/,
                            root-rv/ (unix_rv.ld, include/),
                            mux.py, xfer.py, term.py, test-shell.py
shell.sh                    build + flash + terminal / board tests
README.md, README.pdf       this document
summary.md, summary.pdf     TLB/SMMU/shared-app/build/run summary
PIC.md, example.md, execution_steps.md  shared-code analysis and worked examples
code-vmem-smmu.md, code-vmem-smmu.pdf   code-paging analysis/design + implementation status (§11)
docs/                       ABSTRACT, ABSTRACT_explained, TLB-SMMU-MIXT, new_app,
                            cpp_apps_design, elf_combinations, psram_flash_apps_design,
                            libraries, dynamic_design, figures/
                            (+ PDFs, build-pdf.sh)
xpacks/                     (not in git) the linked tools
build/xpacks/               (not in git) the µOS++ and SCL clones
build/arm, build/riscv      (not in git) the two builds
```

## 8.1 `tests/rp2350-unix-lite/`: the OS, despite the name

The folder holds **the OS itself**, not an old test. It is the "lite" part
of the original tree (`mmu/tlb_smmu/tests/rp2350-unix-lite`), on which
RP2350-UnixMixt was built, copied with its original name. The build cannot
work without it:

| File / folder | Used by | What it is |
|---|---|---|
| `main.cpp` | `CMakeLists.txt` (both roots) | the OS: shell, process table and SRAM pool, system calls (`g_unix_api`), Core 1 switching, boot self-test |
| `fat32.cpp`, `fat32.h` | `CMakeLists.txt` | the FAT32 driver for SD partition 1 |
| `unix.ld` | `CMakeLists.txt` (ARM root) | the linker script of the ARM root (the RISC-V root uses `tests/rp2350-unix-mixt/root-rv/unix_rv.ld`) |
| `unix_abi.h` | the OS, libunix, the supervisors | the app ABI: the `unix_api_t` table and the argument block |
| `libunix/` | `cmake/guest-apps.cmake`, the example Makefiles (`elf-app.mk`) | the C library of the apps, for both ISAs: `crt0` (`main (argc, argv)`), `printf`, strings, the calls into the OS |
| `apps/*.c`, `apps/ipc_ring.h`, `apps/app_elf.ld` | `cmake/guest-apps.cmake`, the example Makefiles (`app_elf.ld`) | the 7 built-in ARM apps and the `.ELF` app linker script (both ISAs) |
| `apps_rv/*.c` | `cmake/guest-apps.cmake` | the 7 built-in RISC-V apps |
| `rv_sup/` | `cmake/guest-apps.cmake` (ARM root) | the RISC-V guest supervisor (`rv_sup.c`, `rv_entry.S`, `rv_sup.ld`); `rv_bridge.h` gives the mailbox |

The original tree also had `apps/calc.c`, an ARM FPU demo app that was
never part of the normal build (only an optional `make app-calc` target).
It is now an example of its own, `tests/rp2350-unix-mixt/calc/`, with a
`Makefile` like the others.

The example apps in `tests/rp2350-unix-mixt/` (`calc/`, `oper/`, `tpc/`,
`tpc-split/`, `cppdemo/`, `cppeh/`) use this folder as their `SDK`
(`make SDK=...`), through `elf-app.mk`: libunix, `unix_abi.h` and
`apps/app_elf.ld`. The ARM image
also keeps the name: `build/arm/rp2350-unix-lite.elf`.

# 9. Differences from the Makefile build in `mmu/tlb_smmu/tests/`

| | Makefile build | This build |
|---|---|---|
| Kernel and ports | local copies (Desktop), the cortexm and rp2xxx copies via xpacks symlinks | dan-maio's branches, cloned, and the two patches |
| Board files | Desktop kernel, and the old riscv `test/boards/pico2` | the dan-maio kernel's `tests/platforms/cortexm-pico2`, `riscv-pico2` (the Arm ones identical; on RISC-V, `clocks.cpp` and `uart.hpp` are newer) |
| RISC-V `__ARM_EABI__` workaround | `-D__ARM_EABI__` + `riscv-eabi-compat.h` | not needed: the kernel sets `OS_BARE_METAL` for RISC-V |
| `libtlb_smmu` | `libtlb_smmu.a` / `libtlb_smmu_rv.a`, `--whole-archive` | INTERFACE target, compiled into the image; placed in SRAM by object path |
| Tools | absolute paths in the Makefiles and `shell.sh` | xPacks of `package.json`, in `xpacks/.bin` |
| Build folders | one per clock / SD mode (`build-arm-interactive-250000-spi42`, ...) | one per root; the options reconfigure it |
| Apps | the original tree's own format | `.ELF` relocatable objects, loaded by `scl::reloc` (Section 6.4) |

# 10. When something goes wrong

| Message | Cause | Fix |
|---|---|---|
| `xpacks/.bin/... is missing: run 'xpm install' first.` | tools not installed | `xpm install` |
| `The compiler is ..., not the xPack in .../xpacks/.bin` | an old build folder, or no preset | `cmake --fresh --preset <root>` |
| `... micro-os-plus-iii is missing: run scripts/clone-deps.sh first.` | µOS++ not cloned | `scripts/clone-deps.sh` |
| `ERROR: the kernel patches do not apply` | another kernel branch | refresh the patches (Section 5.3) |
| `ERROR: OpenOCD not found` | `xpm install` failed, or a wrong `OPENOCD` | `xpm install`; unset `OPENOCD` |
| `ERROR: flashing failed` + OpenOCD log | probe not connected, or the chip is locked up | check the cable; a rescue reset is part of the next attempt |
| `--mux`: `board did not respond` | another program has the serial port open | close it and try again |

The full handbook of the OS (shell, terminals, OpenOCD, writing apps) is
`docs/TLB-SMMU-MIXT.md`. The overview is `docs/ABSTRACT.md`.
