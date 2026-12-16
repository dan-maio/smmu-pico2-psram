# Makefile - builds the four TPC-SPLIT apps on their own, without the OS
# build: TSND.BIN / TRCV.BIN (ARM) and TSND-RV.BIN / TRCV-RV.BIN (RISC-V),
# all from tpc_split.c (-DTPCS_SENDER selects the sender).
#
#   make            # the four apps
#   make clean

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

all: TSND.BIN TRCV.BIN TSND-RV.BIN TRCV-RV.BIN

TSND.elf: tpc_split.c
	$(ARM_CC) $(ARM_FLAGS) -DTPCS_SENDER $< -o $@

TRCV.elf: tpc_split.c
	$(ARM_CC) $(ARM_FLAGS) $< -o $@

TSND-RV.elf: tpc_split.c
	$(RV_CC) $(RV_FLAGS) -DTPCS_SENDER $< -o $@ -lgcc

TRCV-RV.elf: tpc_split.c
	$(RV_CC) $(RV_FLAGS) $< -o $@ -lgcc

%.BIN: %.elf
	$(if $(findstring -RV,$@),$(RV_OBJ),$(ARM_OBJ)) -O binary $< $@

clean:
	rm -f *.elf *.BIN

.PHONY: all clean
