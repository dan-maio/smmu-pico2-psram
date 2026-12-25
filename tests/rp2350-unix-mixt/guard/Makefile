# Makefile - builds guard-arm.elf (ARM, hard float) and guard-riscv.elf (RISC-V,
# soft float) from guard.c, on their own, without the OS build.
# The flags are in ../elf-app.mk.
#
#   make            # both apps
#   make clean

include ../elf-app.mk

all: guard-arm.elf guard-riscv.elf

guard-arm.elf: guard.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

guard-riscv.elf: guard.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
