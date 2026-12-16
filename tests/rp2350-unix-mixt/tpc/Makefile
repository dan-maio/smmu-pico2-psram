# Makefile - builds TPC.BIN (ARM) and TPC-RV.BIN (RISC-V) on its own,
# without the OS build. Needs only the two xPack compilers and the app ABI
# headers (unix_abi.h, rv_bridge.h) and linker scripts of the OS tree.
#
#   make            # both apps -> TPC.BIN, TPC-RV.BIN
#   make clean
#
# Override XPACKS_BIN / SDK when the folder is somewhere else, e.g.
#   make SDK=/path/micro-os-tlb-smmu-elf/tests/rp2350-unix-lite \
#        XPACKS_BIN=/path/micro-os-tlb-smmu-elf/xpacks/.bin

ROOT       ?= ../../..
XPACKS_BIN ?= $(ROOT)/xpacks/.bin
SDK        ?= $(ROOT)/tests/rp2350-unix-lite

ARM_CC  = $(XPACKS_BIN)/arm-none-eabi-gcc
ARM_OBJ = $(XPACKS_BIN)/arm-none-eabi-objcopy
RV_CC   = $(XPACKS_BIN)/riscv-none-elf-gcc
RV_OBJ  = $(XPACKS_BIN)/riscv-none-elf-objcopy

# The same flags the OS build uses for its own apps (cmake/guest-apps.cmake).
COMMON    = -Os -ffreestanding -nostdlib -fPIC -std=gnu11 -Wall -Wextra \
            -I$(SDK) -I$(SDK)/rv_sup
ARM_FLAGS = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 $(COMMON) \
            -T$(SDK)/apps/app.ld -Wl,--build-id=none
RV_FLAGS  = -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 $(COMMON) \
            -T$(SDK)/apps_rv/app_rv.ld -Wl,--build-id=none -Wl,--no-warn-rwx-segments

all: TPC.BIN TPC-RV.BIN

TPC.elf: tpc.c
	$(ARM_CC) $(ARM_FLAGS) $< -o $@

TPC-RV.elf: tpc.c
	$(RV_CC) $(RV_FLAGS) $< -o $@ -lgcc

TPC.BIN: TPC.elf
	$(ARM_OBJ) -O binary $< $@

TPC-RV.BIN: TPC-RV.elf
	$(RV_OBJ) -O binary $< $@

clean:
	rm -f *.elf *.BIN

.PHONY: all clean
