# Makefile - builds calc-arm.elf (ARM, hardware FPU) on its own, without the OS
# build. CALC maps 8 MB at 0x60000000, does a float sum on the FPU over 16
# pages, writes /CALC.LOG and returns 0x300 + asid when right. It is the
# FPU sample, so ARM only. The flags are in ../elf-app.mk.
#
#   make            # calc-arm.elf
#   make clean

include ../elf-app.mk

all: calc-arm.elf

calc-arm.elf: calc.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
