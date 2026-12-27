# elf-app.mk - what every app Makefile in tests/rp2350-unix-mixt/ shares.
#
# An app is an .ELF file: a normal program, int main (int argc, char** argv),
# linked with libunix (crt0 + printf + the calls into the OS) into one
# relocatable object (-r). The OS loads it with SCL's scl::reloc: it places
# it in the process slot and applies the relocations at exec. The same
# source builds for both ISAs:
#
#   name-arm.elf     ARM Cortex-M33, hardware FPU
#   name-riscv.elf   Hazard3 RISC-V, floats in libgcc (no FPU)
#
# An app that uses libraries just calls them: at exec the OS finds the
# .lib files on the card that define what the app imports (libs/,
# docs/libraries.md). Its name does not matter.
#
# An app Makefile sets its paths if needed, includes this file, and writes
# its rules with $(ARM_CC) / $(RV_CC) (or the C++ ones) and the flags below.

ROOT       ?= ../../..
XPACKS_BIN ?= $(ROOT)/xpacks/.bin
SDK        ?= $(ROOT)/tests/rp2350-unix-lite
LIBUNIX    ?= $(SDK)/libunix

ARM_CC      = $(XPACKS_BIN)/arm-none-eabi-gcc
ARM_CXX     = $(XPACKS_BIN)/arm-none-eabi-g++
ARM_OBJCOPY = $(XPACKS_BIN)/arm-none-eabi-objcopy
RV_CC       = $(XPACKS_BIN)/riscv-none-elf-gcc
RV_CXX      = $(XPACKS_BIN)/riscv-none-elf-g++
RV_OBJCOPY  = $(XPACKS_BIN)/riscv-none-elf-objcopy

# Both ISAs: plain code (the OS relocates it), no libc, a partial link (-r)
# laid out by app_elf.ld (it merges the many small sections of C/C++ into a
# few; --force-group-allocation lets the C++ groups merge too).
ELF_COMMON = -Os -ffreestanding -nostdlib -fno-pic -Wall -Wextra -I$(LIBUNIX) \
             -r -Wl,--force-group-allocation -T$(SDK)/apps/app_elf.ld
# ARM: -mlong-calls = calls through a 32-bit address (the OS may be far).
ARM_FLAGS  = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
             -mlong-calls $(ELF_COMMON)
# RISC-V: PC-relative code (-mcmodel=medany), no linker relaxation (the
# loader does not relax), no gp-relative small data, no unwind tables.
RV_FLAGS   = -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 \
             -mcmodel=medany -mno-relax -msmall-data-limit=0 \
             -fno-asynchronous-unwind-tables -fno-unwind-tables $(ELF_COMMON)
# The µOS++ API (native apps, each on its own root): the kernel's headers and
# the definitions that set its object layouts. They must match the kernel's
# build (CMakeLists.txt, cmake/board-rp2350-*.cmake); the headers need the
# hosted C++ library headers, so such an app is built without -ffreestanding
# (ARM/RV_UOS_APP_FLAGS: the flags without -ffreestanding, then these).
UOS_PKGS   ?= $(ROOT)/build/xpacks/@micro-os-plus
ARM_UOS_FLAGS = -DOS_USE_OS_APP_CONFIG_H -DOS_NCPU=2 -DOS_USE_SMP_SCHEDULER=1 \
             -D__ARM_ARCH_8M_MAIN__ -DHW_BUILD \
             -I$(UOS_PKGS)/micro-os-plus-iii/include \
             -I$(UOS_PKGS)/micro-os-plus-iii-cortexm/include \
             -I$(UOS_PKGS)/micro-os-plus-iii-cortexm/include-rp2350 \
             -I$(UOS_PKGS)/micro-os-plus-iii-devices-rp2xxx/soc/rp2350/include \
             -I$(UOS_PKGS)/micro-os-plus-iii-devices-rp2xxx/soc/rp2350/include/cmsis \
             -I$(UOS_PKGS)/micro-os-plus-iii/tests/platforms/cortexm-pico2/include \
             -Wno-unused-parameter -Wno-return-type
ARM_UOS_APP_FLAGS = $(filter-out -ffreestanding,$(ARM_FLAGS)) $(ARM_UOS_FLAGS)
# The same for RISC-V apps on the RISC-V root (cmake/board-rp2350-riscv.cmake).
RV_UOS_FLAGS = -DOS_USE_OS_APP_CONFIG_H -DOS_NCPU=2 -DOS_USE_SMP_SCHEDULER=1 -DHW_BUILD \
             -DRISCV_USER_MODE -DPORT_GREETING='""' \
             -I$(ROOT)/tests/rp2350-unix-mixt/root-rv/include \
             -I$(UOS_PKGS)/micro-os-plus-iii/tests/platforms/riscv-pico2/include \
             -I$(UOS_PKGS)/micro-os-plus-iii-riscv/include \
             -I$(UOS_PKGS)/micro-os-plus-iii/include \
             -Wno-unused-parameter -Wno-return-type
RV_UOS_APP_FLAGS = $(filter-out -ffreestanding,$(RV_FLAGS)) $(RV_UOS_FLAGS)

CXX_FLAGS  = -std=gnu++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics \
             -fno-use-cxa-atexit
C_FLAGS    = -std=gnu11

# libunix and libgcc (ARM: libgcc without its unwinder, see libunix/Makefile).
ARM_LIBS   = $(LIBUNIX)/build-arm/crt0-arm.o $(LIBUNIX)/build-arm/libunix-arm.a \
             $(LIBUNIX)/build-arm/libgcc-app-arm.a
RV_LIBS    = $(LIBUNIX)/build-rv/crt0-rv.o $(LIBUNIX)/build-rv/libunix-rv.a -lgcc

# What the loader does not use: symbols no relocation names, the notes.
ARM_STRIP  = --strip-unneeded -R .comment -R .ARM.attributes
RV_STRIP   = --strip-unneeded -R .comment -R .riscv.attributes

# The app Makefile's own "all" stays the default target.
.DEFAULT_GOAL := all

libunix:
	$(MAKE) -s -C $(LIBUNIX)

.PHONY: libunix
