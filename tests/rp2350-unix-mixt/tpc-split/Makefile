# Makefile - builds the four TPC-SPLIT apps from tpc_split.c, on their own,
# without the OS build: tsnd-arm.elf / trcv-arm.elf (ARM) and tsnd-riscv.elf /
# trcv-riscv.elf (RISC-V). The senders add -DTPCS_SENDER. The flags are in
# ../elf-app.mk.
#
#   make            # the four apps
#   make clean

include ../elf-app.mk

all: tsnd-arm.elf trcv-arm.elf tsnd-riscv.elf trcv-riscv.elf

tsnd-arm.elf: tpc_split.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) -DTPCS_SENDER $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

trcv-arm.elf: tpc_split.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

tsnd-riscv.elf: tpc_split.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) -DTPCS_SENDER $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

trcv-riscv.elf: tpc_split.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
