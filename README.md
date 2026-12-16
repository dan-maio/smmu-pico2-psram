# micro-os-tlb-smmu

RP2350-UnixMixt, the OS of `tlb_smmu/tests/rp2350-unix-mixt`, built with CMake
on µOS++ IIIe SMP. There are no absolute paths in the project. Both roots are
built from the same sources:

| Root   | Preset  | Cores        | Guest ISA on Core 1          | Image                                  |
|--------|---------|--------------|------------------------------|----------------------------------------|
| ARM    | `arm`   | 2x Cortex-M33 | Hazard3 (RISC-V apps, `rv_sup`) | `build/arm/rp2350-unix-lite.elf`     |
| RISC-V | `riscv` | 2x Hazard3   | Cortex-M33 (ARM apps, `arm_sup`) | `build/riscv/rp2350-unix-mixt-rv.elf` |

Each image carries in flash the apps it installs on the SD card at boot:
- the ARM apps (`HELLO` … `CASE`) and the RISC-V apps (`HELLO_RV` … `QUIET_RV`);
- the two solvers, `MAT-ARM.BIN` and `MAT-RV.BIN`;
- the guest supervisor for the other ISA.

## What is needed

- `arm-none-eabi-gcc` and `riscv-none-elf-gcc`. Both are needed for both roots,
  because each root also builds apps for the other ISA.
- `cmake` ≥ 3.25, `ninja`, `python3` and `git`.
- For flashing, an RP2350-capable `openocd`, such as the xPack one.

The tools are looked up on `PATH`. The two compilers do not have to be on it:
set `ARM_TOOLCHAIN` / `RV_TOOLCHAIN` to their `bin` folders instead.
`CMakePresets.json` and `shell.sh` put those folders first in `PATH`:

```sh
export ARM_TOOLCHAIN=<...>/arm-none-eabi-gcc/<version>/.content/bin
export RV_TOOLCHAIN=<...>/riscv-none-elf-gcc/<version>/.content/bin
export OPENOCD=<...>/openocd/<version>/.content/bin/openocd   # shell.sh only
```

## 1. Fetch µOS++ (once)

```sh
scripts/clone-deps.sh            # into build/xpacks/@micro-os-plus/
```

This clones only the packages the two roots use, from
`https://github.com/dan-maio`:

| Package                            | Branch           | Used as                                             |
|------------------------------------|------------------|-----------------------------------------------------|
| `micro-os-plus-iii`                | `smp-2026-11-27` | `micro-os-plus::iii` (kernel) + its `tests/platforms` board files |
| `micro-os-plus-iii-cortexm`        | `smp`            | `micro-os-plus::cortexm-rp2350`                     |
| `micro-os-plus-iii-devices-rp2xxx` | `smp`            | `micro-os-plus::soc-rp2350`                         |
| `micro-os-plus-iii-riscv`          | `smp`            | `micro-os-plus::riscv`                              |

The script then commits the local kernel patches in
`patches/micro-os-plus-iii/` on a branch named `tlb-smmu-local`:
- `scheduler::cpu_online()`: CPU hot-plug, used by `main.cpp` when Core 1
  leaves to run the other ISA;
- SMP wake placement: a woken thread goes to an idle CPU.

The same layout is used by the suite's `xpm run link-deps`. Each package is
added with `add_subdirectory()` and used through its INTERFACE targets. Running
the script again does nothing that is already done. To use other branches or a
mirror, set `UOS_GIT_BASE`, `UOS_KERNEL_BRANCH`, `UOS_CORTEXM_BRANCH`,
`UOS_RISCV_BRANCH` or `UOS_RP2XXX_BRANCH`.

## 2. Build

```sh
cmake --preset arm   && cmake --build --preset arm
cmake --preset riscv && cmake --build --preset riscv
```

Options, given as `-D` at configure time (they replace the old Makefile
variables):

| Option              | Default  | Meaning                                         |
|---------------------|----------|-------------------------------------------------|
| `SYS_KHZ`           | `250000` | system clock                                    |
| `SD_SPI_MHZ`        | `42`     | SD clock                                        |
| `SD_PIO_SDIO`       | `OFF`    | PIO0 4-bit SDIO instead of SPI1                 |
| `FRAMES_KB`         | `128`    | SRAM page frames                                |
| `INTERACTIVE_SHELL` | `ON` in the presets | UART shell; `OFF` runs the self-test |
| `EXTRA_DEFS`        | empty    | extra definitions, a `;` list                    |
| `UOS_XPACKS_DIR`    | `build/xpacks` | where `@micro-os-plus/` is              |
| `ARM_GCC`, `RV_GCC` | from `PATH` | the compilers for the guest apps            |

## 3. Flash and run

`shell.sh` keeps the options of the `rp2350-unix-mixt` one. It builds with
CMake, fetches µOS++ first if `build/xpacks` is empty, and then flashes:

```sh
./shell.sh --root arm --mux
./shell.sh --root riscv --mux
```

## Layout

```
CMakeLists.txt              the OS image, options, µOS++ packages
CMakePresets.json           arm / riscv  ->  build/arm, build/riscv
cmake/toolchains/           arm-none-eabi-gcc / riscv-none-elf-gcc (from micro-os-plus-iii tests)
cmake/board-rp2350-*.cmake  micro-os-plus::board for each root (kernel tests/platforms files)
cmake/guest-apps.cmake      apps, solvers, rv_sup / arm_sup, seed_apps*.h
cmake/seed-apps.py          writes seed_apps*.h
scripts/clone-deps.sh       the clone + patch procedure
patches/micro-os-plus-iii/  local kernel patches
tlb_smmu/                   libtlb_smmu sources + CMakeLists.txt (tlb-smmu::tlb-smmu, INTERFACE)
tests/rp2350-unix-lite/     main.cpp, fat32, ARM apps, RISC-V apps, rv_sup, unix.ld
tests/rp2350-unix-mixt/     arm_sup, shared/, solver/, root-rv/ (unix_rv.ld, os-app-config.h), mux.py, xfer.py, term.py
shell.sh                    build + flash + terminal / mux
```

## Differences from the Makefile build

- The kernel, the ports and the board files are dan-maio's, not the copies on
  the Desktop. The Cortex-M33 board files were already identical. Two RISC-V
  board files are newer:
  - `clocks.cpp` releases both cores from PSM `FRCE_OFF` after a reboot;
  - `uart.hpp` adds `write_uart_only()` and `uart1`.
- The RISC-V root no longer needs `-D__ARM_EABI__` and `riscv-eabi-compat.h`.
  The newer kernel turns on its bare-metal code for RISC-V by itself
  (`OS_BARE_METAL`, `cmsis-plus/os-bare-metal.h`).
- `__FILE__` is relative to the project (`-fmacro-prefix-map`), so the flash
  image is the same whatever folder the project is in.
- The libtlb_smmu sources are compiled into the image, not into a static
  library. The linker scripts used to put that code in SRAM by archive name
  (`*libtlb_smmu.a:`). They now match the object path (`*/tlb_smmu/src/*`),
  so the code is still placed in SRAM, and `.data` is the same size as in the
  Makefile builds.

## Documentation

`docs/` holds updated copies of `ABSTRACT.md`, `ABSTRACT_explained.md` and
`TLB-SMMU-MIXT.md`, with their PDFs (`docs/build-pdf.sh`). Paths in them are
relative to this folder, and they describe this CMake build. The other
documents are in the parent `mmu/docs/`.
