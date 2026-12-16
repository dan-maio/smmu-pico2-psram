# Makefile - builds tpc-arm.elf (ARM) and tpc-riscv.elf (RISC-V) from tpc.c, on
# their own, without the OS build. The flags are in ../elf-app.mk.
#
#   make            # both apps
#   make clean

include ../elf-app.mk

all: tpc-arm.elf tpc-riscv.elf

tpc-arm.elf: tpc.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

tpc-riscv.elf: tpc.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
