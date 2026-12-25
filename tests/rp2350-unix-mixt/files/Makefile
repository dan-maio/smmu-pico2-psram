# Makefile - builds files-arm.elf (ARM, hard float) and files-riscv.elf (RISC-V,
# soft float) from files.c, on their own, without the OS build.
# The flags are in ../elf-app.mk.
#
#   make            # both apps
#   make clean

include ../elf-app.mk

all: files-arm.elf files-riscv.elf

files-arm.elf: files.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

files-riscv.elf: files.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
