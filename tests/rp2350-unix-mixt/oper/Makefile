# Makefile - builds OPER.BIN (ARM, hard float) and OPER-RV.BIN (RISC-V,
# soft float) from oper.cpp (C++), on their own, without the OS build.
#
#   make            # both apps
#   make clean

ROOT       ?= ../../..
XPACKS_BIN ?= $(ROOT)/xpacks/.bin
SDK        ?= $(ROOT)/tests/rp2350-unix-lite

ARM_CXX = $(XPACKS_BIN)/arm-none-eabi-g++
ARM_OBJ = $(XPACKS_BIN)/arm-none-eabi-objcopy
RV_CXX  = $(XPACKS_BIN)/riscv-none-elf-g++
RV_OBJ  = $(XPACKS_BIN)/riscv-none-elf-objcopy

# The flags the OS build uses for its own apps (cmake/guest-apps.cmake),
# with C++ instead of C: no exceptions, no RTTI, no static-init guards, no
# atexit (there is no C++ runtime on the board).
COMMON    = -Os -ffreestanding -nostdlib -fPIC -std=gnu++20 -Wall -Wextra \
            -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit \
            -I$(SDK) -I$(SDK)/rv_sup
# ARM: -mfloat-abi=hard -mfpu=fpv5-sp-d16 = single-precision FPU instructions.
ARM_FLAGS = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 $(COMMON) \
            -T$(SDK)/apps/app.ld -Wl,--build-id=none
# RISC-V: no 'f' in -march (Hazard3 has no FPU): float = libgcc calls (-lgcc).
RV_FLAGS  = -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 $(COMMON) \
            -T$(SDK)/apps_rv/app_rv.ld -Wl,--build-id=none -Wl,--no-warn-rwx-segments

all: OPER.BIN OPER-RV.BIN

OPER.elf: oper.cpp
	$(ARM_CXX) $(ARM_FLAGS) $< -o $@

OPER-RV.elf: oper.cpp
	$(RV_CXX) $(RV_FLAGS) $< -o $@ -lgcc

OPER.BIN: OPER.elf
	$(ARM_OBJ) -O binary $< $@

OPER-RV.BIN: OPER-RV.elf
	$(RV_OBJ) -O binary $< $@

clean:
	rm -f *.elf *.BIN

.PHONY: all clean
