# Makefile - builds CALC.BIN (ARM only, hardware FPU) on its own, without
# the OS build. CALC maps 8 MB at 0x60000000, does a float sum on the FPU
# over 16 pages, writes /CALC.LOG and returns 0x300 + asid when right.
#
#   make            # CALC.BIN
#   make clean

ROOT       ?= ../../..
XPACKS_BIN ?= $(ROOT)/xpacks/.bin
SDK        ?= $(ROOT)/tests/rp2350-unix-lite

ARM_CC  = $(XPACKS_BIN)/arm-none-eabi-gcc
ARM_OBJ = $(XPACKS_BIN)/arm-none-eabi-objcopy

# The same flags the OS build uses for its own apps (cmake/guest-apps.cmake).
ARM_FLAGS = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
            -Os -ffreestanding -nostdlib -fPIC -std=gnu11 -Wall -Wextra \
            -I$(SDK) -T$(SDK)/apps/app.ld -Wl,--build-id=none

all: CALC.BIN

CALC.elf: calc.c
	$(ARM_CC) $(ARM_FLAGS) $< -o $@

CALC.BIN: CALC.elf
	$(ARM_OBJ) -O binary $< $@

clean:
	rm -f *.elf *.BIN

.PHONY: all clean
