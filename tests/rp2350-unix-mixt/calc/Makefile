# Makefile - builds CALC.ELF (ARM, hardware FPU) on its own, without the OS
# build. CALC maps 8 MB at 0x60000000, does a float sum on the FPU over 16
# pages, writes /CALC.LOG and returns 0x300 + asid when right. It is the
# FPU sample, so ARM only. The flags are in ../elf-app.mk.
#
#   make            # CALC.ELF
#   make clean

include ../elf-app.mk

all: CALC.ELF

CALC.ELF: calc.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.ELF *.ELF.full *.elf *.BIN

.PHONY: all clean
