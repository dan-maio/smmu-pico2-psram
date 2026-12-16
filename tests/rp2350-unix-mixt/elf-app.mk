# elf-app.mk - what every app Makefile in tests/rp2350-unix-mixt/ shares.
#
# An app is an .ELF file: a normal program, int main (int argc, char** argv),
# linked with libunix (crt0 + printf + the calls into the OS) into one
# relocatable object (-r). The OS loads it with SCL's scl::reloc: it places
# it in the process slot and applies the relocations at exec. The same
# source builds for both ISAs:
#
#   NAME.ELF      ARM Cortex-M33, hardware FPU
#   NAME-RV.ELF   Hazard3 RISC-V, floats in libgcc (no FPU)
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
# C++ without a runtime on RISC-V (new, exceptions: only ARM apps, native).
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
