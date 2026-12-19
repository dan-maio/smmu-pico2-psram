# Configuration and build reference — dyn/PSRAM tree

Verified against `micro-os-tlb-smmu-elf-opt-dyn-share-stream_reloc` (branch
`micro-os-tlb-smmu-elf-opt-dyn-share-stream_reloc`) on 19 December 2026. Re-check with the
current tree before editing; update this file when build/config changes.

## 1. Tools, clones and patches

- Pinned in `package.json` and linked into `xpacks/.bin/` by `xpm install`:
  - `@xpack-dev-tools/arm-none-eabi-gcc` `15.2.1-1.1.1`
  - `@xpack-dev-tools/riscv-none-elf-gcc` `15.2.0-1.1`
  - `@xpack-dev-tools/openocd` `0.12.0-7.1`
- `CMakeLists.txt` requires `CMAKE_C_COMPILER` under the project's
  `xpacks/.bin/`; `shell.sh` runs `xpm install` if the folder is missing
  or incomplete.
- Host requirements: CMake ≥3.25 for presets (`cmake_minimum_required`
  3.20), Ninja, Python 3, Git, xpm.
- `scripts/clone-deps.sh` clones/patches under `build/xpacks/`:
  - `@micro-os-plus/micro-os-plus-iii` branch `smp-2026-11-27` + 6
    patches in `patches/micro-os-plus-iii/` (applied on local branch
    `tlb-smmu-local`);
  - `micro-os-plus-iii-cortexm`, `micro-os-plus-iii-riscv`,
    `micro-os-plus-iii-devices-rp2xxx` branches `smp`;
  - `@dan-maio/SCL-shared-new` branch `master` + `common-elf-reader`
    submodule, with 7 patches in `patches/SCL-shared-new/` (0001–0007)
    and 1 patch in `patches/elf32_read_parse-new/`.
  - Overrides: `UOS_GIT_BASE`, `UOS_KERNEL_BRANCH`,
    `UOS_CORTEXM_BRANCH`, `UOS_RISCV_BRANCH`, `UOS_RP2XXX_BRANCH`,
    `SCL_GIT_BASE`, `SCL_BRANCH`.

## 2. Presets, roots, final images

No WeAct/pico2 board profiles here: one `os_config.json`, two root
presets.

| Preset | Root | Toolchain | Build dir | Final ELF |
|---|---|---|---|---|
| `arm` | 2× Cortex-M33 SMP; Core 1 guest Hazard3 (`rv_sup`) | `cmake/toolchains/arm-none-eabi-gcc.cmake` | `build/arm` | `rp2350-unix-lite.elf` |
| `riscv` | 2× Hazard3 SMP; Core 1 guest Cortex-M33 (`arm_sup`) | `cmake/toolchains/riscv-none-elf-gcc.cmake` | `build/riscv` | `rp2350-unix-mixt-rv.elf` |

Board: Waveshare RP2350-PiZero (RP2350B, 520 KB SRAM, 16 MB QSPI flash,
8 MB QSPI PSRAM, microSD). Presets: Ninja, `xpacks/.bin` first in PATH,
`INTERACTIVE_SHELL=ON`; `shell.sh` also forces `-DINTERACTIVE_SHELL=ON`.

## 3. `os_config.json` — current keys, values, derived values

`cmake/os-config.cmake` converts every section/key to uppercase defines in
`build/<root>/gen/os_config.h` and decimal `CFG_<KEY>` CMake variables;
editing the JSON triggers reconfigure. Missing/non-numeric values fail.

| Section / key | Value | Meaning |
|---|---:|---|
| `sram.frames_kb` | `128` | nominal 4 KB page frames of TLB in shared SRAM arena |
| `sram.frames_min_kb` | `64` | TLB floor in arena (16 frames), kept when pool borrows |
| `sram.max_procs` | `6` | process slots / table entries (up to 11 limited by guest mailbox max) |
| `sram.default_stack_kb` | `16` | default main-thread stack |
| `sram.thread_stack_kb` | `4` | default second-thread stack, allocated at create |
| `sram.uos_threads_per_proc` | `2` | extra µOS++ API threads allowed (ARM root); stacks from heap |
| `sram.default_heap_kb` | `8` | default initial heap |
| `sram.sram_pool_kb_arm` | `260` | ARM root nominal pool contribution to SRAM arena |
| `sram.sram_pool_kb_riscv` | `216` | RISC-V root nominal pool contribution (rest of RAM stays µOS++ heap) |
| `guest.guest_max_tasks` | `6` | mailbox guest tasks, `max_procs..11` (1 KB mailbox) |
| `psram.app_area_base` | `"0x11080000"` | PSRAM app area base (cached alias) |
| `psram.app_area_kb` | `512` | app area size; last 256 KB cached apps' globals (`Cache Data`), first 256 KB fallback RAM code/temp stream buffers (cached code streams to flash) |
| `psram.app_area_align` | `32` | block alignment (power of 2, ≥8) |
| `psram.app_area_blocks` | `96` | app-area block table entries |
| `psram.lib_window_base` | `"0x11100000"` | fixed library-window base (must equal `0x11100000`) |
| `psram.lib_window_kb` | `64` | one slot's library data window; header 528 B + globals |
| `psram.lib_area_kb` | `512` | total library-window PSRAM; must fit `max_procs×lib_window_kb`, ≤4096 |
| `psram.psram_heap_kb` | `1024` | ARM root PSRAM heap area (`PSRAM_HEAP_ROOT_KB`; 0 on RISC-V); taken from swap |
| `flash.flash_base` | `"0x10000000"` | XIP flash base |
| `flash.flash_mb` | `16` | flash size (hardware match) |
| `flash.app_store_base` | `"0x10400000"` | flash app store base, 4 KB aligned, above kernel |
| `flash.app_store_mb` | `12` | app store size (code cache + data files) |

### Derived and checked values (`cmake/os-config.cmake`)

- `CFG_SRAM_POOL_KB` = ARM/RISC-V pool key; `SRAM_POOL_KB` emitted.
- `CFG_TLB_MAX_THREAD_BINDS = max_procs × (2 + uos_threads_per_proc)`
  (currently 6×4 = 24, must ≤64); emitted as `TLB_MAX_THREAD_BINDS`.
- `CFG_DL_EXIDX_MAX = max(16, 4 × max_procs)` (currently 24); passed by
  `CMakeLists.txt` as `DL_EXIDX_MAX` compile definition.
- `PSRAM_HEAP_BASE = LIB_WINDOW_BASE + LIB_AREA_KB*1024` =
  `0x11180000` currently; `PSRAM_HEAP_ROOT_KB` = 1024 ARM / 0 RISC-V;
  `TLB_PSRAM_SWAP_OFF = (LIB_WINDOW_BASE-0x11000000) + (LIB_AREA_KB +
  PSRAM_HEAP_ROOT_KB)*1024` = 2.5 MB ARM (`0x15280000` uncached) /
  1.5 MB RISC-V (`0x15180000` uncached); passed as compile definition.
- Validation checks include: `max_procs ≥1`; `guest_max_tasks 1..11` and
  `≥max_procs`; `frames_kb` multiple 4, 4..2048 (`TLB_MAX_FRAMES 512`);
  `frames_min_kb` multiple 4, 32..frames_kb; stacks 1..64 KB; thread-bind
  product ≤64; each pool multiple of 4 KB and ≥
  `default_stack_kb+default_heap_kb+thread_stack_kb`; app area inside
  `0x11080000..0x110FFFFF`, ≥320 KB, aligned; `app_area_align` power of 2
  ≥8; `app_area_blocks ≥2`; `lib_window_base == 0x11100000`;
  `lib_window_kb` multiple 4 ≥4; `lib_area_kb` multiple 4 ≤4096 and
  ≥`max_procs×lib_window_kb`; `psram_heap_kb` multiple 4 and
  `lib_area_kb+psram_heap_kb ≤4096`; app store 4 KB aligned inside flash.
- Linker asserts:
  - ARM `unix.ld`: `__flash_image_end ≤ __os_app_store_base`,
    `__flash_image_end ≤ 0x103F0000`, `.rv_sup_xip + size ≤
    __os_app_store_base`; RAM data/bss do not overlap.
  - RISC-V `unix_rv.ld`: `__flash_image_end ≤ __os_app_store_base`;
    `_Heap_Begin + 46K ≤ _Heap_Limit` (µOS++ heap must keep ≥46 KB).
- Current `--all` memory/image baseline (verified from maps/build):
  - ARM root: RAM ends `0x2007C000`; `.bss` ends `0x20071790`; µOS++
    heap `.heap` `0x20071790` +`0x8000` (32 KB), boot stack `0x20079790`
    +`0x2000` to `0x2007B790` (2,160 B spare to `0x2007C000`); `rv_sup`
    8 KB at `0x2007C000`; mailbox `0x2007F000`; stack top `0x20080000`;
    `__flash_image_end = 0x1021d470`; `.rv_sup_xip` at `0x103F0000`
    size `0x8448` (33,864 B), `rv_sup.bin` 5,688 B,
    `rv_sup_xip.bin` 33,864 B.
  - RISC-V root: RAM ends `0x2007A000`; `arm_sup` 20 KB at
    `0x2007A000` (`arm_sup.bin` 19,008 B); µOS++ heap from
    `0x2006D8D0` to limit `0x2007A000` (50,992 B); `__flash_image_end =
    0x1022f700`.
  - Seeded files `--all`: `SEED_NAPPS = 92` = 58 `.elf` (20 built-in +
    18 standalone examples + 20 library test apps) + 34 `.lib` (17 per
    ISA).
    The boot self-test count depends on selection: with `--all`, README
    quotes ARM ~327 checks / RISC-V ~323 checks (counts marked
    first-boot skips vary); always record actual board output instead of
    guessing. Host gate is 42/42; optional `huge` fixture (>300 KB code,
    >500 KB file) is built separately and added with `--app`, not in
    `--all`. `test-shell.py` default checks cover shell/FAT32, apps,
    `shm_cpp`, and shared-library tests; `--mat` adds 3 long solvers (run
    manually for exact count if needed).

## 4. CMake options (`CMakeLists.txt`)

| Option | Default | Notes |
|---|---|---|
| `SYS_KHZ` | `250000` | system clock kHz |
| `SD_SPI_MHZ` | `42` | SD SPI clock MHz (41.66 MHz actual); `shell.sh --sd-mhz` |
| `SD_PIO_SDIO` | `OFF` | `ON` = PIO0 4-bit SDIO (`shell.sh --sdio`; needs power cycle after SPI) |
| `INTERACTIVE_SHELL` | `OFF` in CMake, `ON` in presets | self-test vs interactive shell (presets set ON; shell.sh passes ON) |
| `EXTRA_DEFS` | empty | extra compile definitions (`;` list, no `-D`) |
| `APPS` | `all` in CMake, `shell.sh` default `none` | built-in app names (`all`, `none`, space/comma list; case/`.elf` insensitive) |
| `EXTRA_APPS` | empty | prebuilt absolute app/library paths (`;` list; shell `--app` repeatable) |
| `UOS_XPACKS_DIR` | `${PROJECT_SOURCE_DIR}/build/xpacks` | folder with `@micro-os-plus/` and `@dan-maio/SCL-shared-new` |

No `BOARD_PROFILE`, `PICO2_NO_PSRAM`, `FRAMES_KB`/`APP_IMAGE_KB` options
(old ones dropped).

Kernel compile definitions: `HW_BUILD`, `OS_NCPU=2`,
`OS_USE_SMP_SCHEDULER=1`, `INTERACTIVE_SHELL`,
`TLB_PSRAM_SWAP_OFF`, `TLB_MAX_THREAD_BINDS`, `DL_EXIDX_MAX`,
`OS_INTEGER_RTOS_MAIN_STACK_SIZE_BYTES` (16 KB ARM root / 8 KB RISC-V),
`EXTRA_DEFS`.

Kernel flags (`main.cpp`, `fat32.cpp`): `-O2 -g3 -ffunction-sections
-fdata-sections -Wall -Wextra -Wno-unused-parameter
-fmacro-prefix-map=${PROJECT_SOURCE_DIR}=`; C `-std=gnu11`; C++
`-std=gnu++20 -fno-exceptions -fno-rtti -fno-use-cxa-atexit`. Link:
`-nostartfiles -Wl,--gc-sections -Wl,-Map,... -T<root ld> --specs=nano.specs
-Wl,--no-warn-rwx-segments`, `--defsym=__os_app_store_base=CFG_APP_STORE_BASE`.
Links kernel objects, `tlb-smmu::tlb-smmu`, `micro-os-plus::board`, `m`,
`scl::reloc`, full `libsupc++.a` (RISC-V with `--wrap=_Unwind_Find_FDE`);
ARM defines `__ARM_ARCH_8M_MAIN__`, `SEMIHOST`, `PICO2_*` pins;
RISC-V board defines `PICO2_PSRAM_COPY`, `TRACE`, etc.

ELF/toolchain flags:
- ARM apps: `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
  -mlong-calls -Os -ffreestanding -nostdlib -fno-pic -Wall -Wextra -r
  -Wl,--force-group-allocation -T<LITE>/apps/app_elf.ld`.
- RISC-V apps: `-march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32
  -mcmodel=medany -mno-relax -msmall-data-limit=0
  -fno-asynchronous-unwind-tables -fno-unwind-tables -Os -ffreestanding
  -nostdlib -fno-pic ... -r ... -T apps/app_elf.ld`; C++ EH variant uses
  `app_elf_eh.ld` and crtbegin/crtend.
- RISC-V kernel/board arch:
  `rv32ima_zicsr_zifencei_zba_zbb_zbs_zbkb_zca_zcb_zcmp`, `ilp32`,
  `medany`; link `rv32imc_zicsr_zifencei ilp32`.
- ARM root `rv_sup`: `ARM_SUP_CFLAGS` `-Os -ffreestanding -nostdlib
  -ffunction-sections -fdata-sections`; links `-lsupc++ -lc_nano -lgcc`,
  `rv_sup.ld`, XIP `.xip` part.
- RISC-V root `arm_sup`: `arm_sup.ld`, links `-lsupc++ -lc_nano -lgcc`;
  fixed at `0x2007A000` (20 KB).

## 5. Source/build ownership (current tree)

| Path | Owns |
|---|---|
| `CMakeLists.txt` | compiler guard, options, µOS++/SCL subdirs, OS objects, `gen-uos-exports.S`, final link |
| `CMakePresets.json` | `base` + `arm`/`riscv` |
| `cmake/toolchains/*.cmake` | cross compiler discovery |
| `cmake/os-config.cmake` | `os_config.json` → `CFG_*` + `gen/os_config.h`, derived/validation |
| `cmake/board-rp2350-{arm,riscv}.cmake` | board platform files/pins/CPU flags (ARM cortexm-pico2, R-V riscv-pico2) |
| `cmake/guest-apps.cmake` | both compiler lookup, libunix/libgcc-app build, `sup_bin`, `app_elf`, `BUILTIN_APPS`, `EXTRA_APPS`, seed header |
| `cmake/seed-apps.py` | embeds supervisor/XIP + seeded files, validates names/sizes/duplicates; `SEED_NAPPS` |
| `cmake/gen-uos-exports.py` | generates sorted µOS++ export table (`g_uos_exports[]`) for ARM native apps |
| `cmake/gen-lib-loc.py` | localize-symbol lists for library builds (used by standalone/CMake? check when editing) |
| `tlb_smmu/CMakeLists.txt` | `tlb-smmu::tlb-smmu` INTERFACE: core/vma/shm/backends/flash/ports + ARM/RV specific files |
| `tests/rp2350-unix-lite/main.cpp` | OS: boot/seeds, shell/PTY/mux, process/arena/pool, loader/flash store, guest switch/proxy, syscalls, self-test |
| `tests/rp2350-unix-lite/fat32.cpp/.h` | FAT32 partition 1 driver (LFN ≤63 chars) |
| `tests/rp2350-unix-lite/unix.ld`, `root-rv/unix_rv.ld` | memory maps/asserts |
| `tests/rp2350-unix-lite/unix_abi.h`, `libunix/` | app ABI + libunix; built by both CMake and standalone Makefile |
| `tests/rp2350-unix-lite/apps{,_rv}/` | 7+7 built-in C apps |
| `tests/rp2350-unix-mixt/{calc,oper,tpc,tpc-split,cppdemo,cppeh,uosapi,fmap,insram,big}/` | standalone examples with Makefiles |
| `tests/rp2350-unix-mixt/solver/` | `mat_arm.c`, `mat_rv.c`, `smp_mat_cpp.cpp`, `mat_common.h` |
| `tests/rp2350-unix-mixt/shm_cpp/` | portable C++ ARM producer / RISC-V consumer loop (`prod.cpp`, `cons.cpp`, header, README) |
| `tests/rp2350-unix-mixt/libs/` | library fixtures + test apps; `libs/Makefile` (not CMake `app_lib`) |
| `tests/rp2350-unix-mixt/host/` | host-Linux portability gate: Makefile, README, `unix_host.h`, `run_host_tests.py` |
| `tests/rp2350-unix-mixt/{mux,term,xfer,test-shell}.py` | host serial/TUI/testing tools |
| `tests/rp2350-unix-mixt/elf-app.mk` | shared standalone app/library Makefile flags |
| `tests/rp2350-unix-mixt/{arm_sup,shared}/`, `tests/rp2350-unix-lite/rv_sup/` | guest supervisors, bridge headers, exports |
| `shell.sh` | build/flash/reset/test/push/pull/attach orchestration |
| `scripts/clone-deps.sh`, `scripts/format-sdcard.sh` | dependency clone/patch, SD MBR/FAT32+swap format |
| `patches/` | local µOS++ (6), SCL (7, 0001–0007), common-elf-reader (1) patches |
| `docs/build-pdf.sh` | figures + all docs/PDFs via pandoc+typst (`PIC` in root loop) |

## 6. Generated files and outputs (`build/<root>/`)

| Path | Produced by | Contents |
|---|---|---|
| `gen/os_config.h` | `cmake/os-config.cmake` | profile + derived defines |
| `gen/seed_apps.h` (ARM) / `gen/seed_apps_rv.h` (RV) | `cmake/seed-apps.py` via `guest-apps.cmake` | supervisor bytes, seeded file arrays, `g_seed_apps[]`, `SEED_NAPPS` (92 with `--all`) |
| `gen/uos_exports.S` | `cmake/gen-uos-exports.py` | sorted µOS++ export table + count |
| `apps/*.ELF`, `apps/*.elf.full` | `app_elf()` | stripped relocatable built-in apps |
| `apps/libunix-{arm,rv}/`, `apps/libunix-*.a`, `apps/libgcc-app-*.a` | guest-apps custom commands | libunix objects/archive and libgcc without unwinder |
| `apps/rv_sup.bin`, `apps/rv_sup_xip.bin` (ARM root); `apps/arm_sup.bin` (RV root) | `sup_bin()` | supervisor raw binaries |
| `apps/rv_sup_fde/unwind-dw2-fde.o` (ARM root) | custom command | libgcc FDE object with malloc/free renamed |
| `rp2350-unix-lite.elf` / `rp2350-unix-mixt-rv.elf` | final link | flash image |
| `rp2350-unix-lite.map` / `rp2350-unix-mixt-rv.map` | linker `-Map` | memory map / `__flash_image_end` |
| `build/host/{bin,lib,obj,run}` | host Makefile | Linux host gate binaries/libs/run scratch |
| `build/.flashed` | `shell.sh` | `<root> <sha256>` of last flashed image |

`seed-apps.py` limits: app file max `CFG_APP_STORE_MB*1024*1024` (current
12 MB; checked at build; runtime fallback PSRAM app-area gap/pool may impose
tighter), `.lib` max 1 MB; FAT name
`[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)?`, ≤63 chars, no duplicate/`README.TXT`.
`xfer.py` push limit reads `os_config.json` min pool (`216 KB` currently)
but the board's actual `rx` buffer is largest free SRAM block and can be
less.

## 7. `shell.sh` options

- Build/flash: `--root arm|riscv` (default arm), `--sd-mhz N`,
  `--sdio`/`--spi`, `--all`, `--apps "LIST"`, `--app FILE` (repeatable,
  relative from caller dir; absolute for CMake), `--flash`,
  `--dev /dev/ttyACMx`. No `--board` option.
- Modes: `--attach`/`-a` (plain terminal), `--mux` (split TUI),
  `--pty` (Linux PTYs), `--test` (mux.py --test + test-shell.py),
  `--push FILE [REMOTE]`, `--pull REMOTE [LOCAL]`, `--cmd "CMD"`.
  `--mux`/`--pty`/`--test` without `--root` attach to the running board
  (no build/flash). `--test` with `--root` implies `--all`.
- Environment: `DEV` (auto-detect XV-Link/CMSIS-DAP then
  `/dev/serial/by-id`/`/dev/ttyACM*`, default `/dev/ttyACM0`), `SYS_KHZ`
  (`250000`), `SD_SPI_MHZ` (`42`), `SD_PIO_SDIO` (`0`), `OPENOCD`
  (`xpacks/.bin/openocd`).
- `--all` calls `make -s -C` for `calc oper tpc tpc-split cppdemo cppeh
  uosapi fmap insram big libs` and adds all `*.elf`/`*.lib` produced as
  `EXTRA_APPS`.
- Flash logic: configure `-DSYS_KHZ -DSD_SPI_MHZ -DSD_PIO_SDIO
  -DINTERACTIVE_SHELL=ON -DAPPS -DEXTRA_APPS`, build preset; skip flash
  only when `build/.flashed` matches root+SHA-256 of final ELF (else reset
  over SWD with rescue); program with `--verify`; success determined by
  `Verified OK` because RISC-V/VTOR changes debug port after reset. OpenOCD
  uses CMSIS-DAP `0416:5951`, 2 MHz SWD, `FLASHSIZE 0x1000000`,
  `target/rp2350.cfg`, rescue reset forcing `ARCHSEL=0` at
  `0x40120158` and PSM PROC1 reset at `0x40018004`.
- Host tools: `mux.py` (split TUI, independent pane scrollback, PTY mode,
  `--test` hardware windows/SHM/keyboard/kill), `term.py`, `xfer.py`
  (CRC32 push/pull, cmd; baud bounce), `test-shell.py` (plain shell tests,
  shared-library apps, `shm_cpp`, `--mat` long solvers).

## 8. App/library counts and current sets (`--all`)

- Built-in apps = 20 (`BUILTIN_APPS` in `cmake/guest-apps.cmake`):
  - 7 ARM + 7 RISC-V base: `hello`, `vmem`, `smp`, `prod`, `cons`,
    `quiet`, `case` (files `*-arm.elf` / `*-riscv.elf`; build names differ
    for smp/prod/cons/case on RV);
  - solvers: `mat-arm.elf`, `mat-riscv.elf`,
    `smp_mat_cpp_arm.elf`, `smp_mat_cpp_rv.elf`;
  - shared-memory loop: `shm_cpp_prod-arm.elf`, `shm_cpp_cons-riscv.elf`.
- Standalone examples (18 apps across ISAs): `calc-arm`;
  `oper-arm/riscv`; `tpc-arm/riscv`; `tsnd-arm/riscv`,
  `trcv-arm/riscv`; `cppdemo-arm`; `cppeh-arm`; `uosapi-arm`;
  `fmap-arm/riscv`; `insram-arm/riscv`; `big-arm/riscv`.
- Library fixtures/test apps (`libs/Makefile`):
  - 17 libraries per ISA (34 total): C `fmif`, `myl1`, `myl2`, `prov`,
    `cons`, `shc`, `cbk`, `c1`, `c2`; C++ `cpp3`, `cppsh`, `shp`, `shq`;
    EH `cppeh`, `ehx`; math `m`; newlib `libc`.
  - Test apps: 10 per ISA (20 total): `myl-fmif-myl1-myl2`, `pc-prov-cons`,
    `cyc-fmif-c1-c2-cpp3`, `eh-cppeh-ehx`, `sh-cppsh`, `sa`, `sb`, `cb`,
    `shx`, `nl`.
- Total `--all`: **58 `.elf` + 34 `.lib` = 92 seeded files**
  (`SEED_NAPPS 92u` in generated headers), matching README.
- `--all` standalone/library files are built by Makefiles only; CMake
  embeds them via `EXTRA_APPS` as data arrays, not CMake source targets.
- `README.md` sections 6.4/7.7/8 are the primary current counts/tree
  references; update them and docs/figures if counts or images change.

## 9. Known doc/script drift to watch

- `docs/psram_flash_apps_design.md` and `docs/dynamic_design.md` keep
  historical design text; look for the *as implemented* / *Implemented*
  annotations for current behavior.
- `shell.sh` header says 18 built-in apps (current 20); treat the build
  list and generated seed arrays as authoritative.
- Always trust current `os_config.json`, CMake files, maps, `main.cpp`,
  `unix_abi.h` and actual board/host test output for exact numbers.
