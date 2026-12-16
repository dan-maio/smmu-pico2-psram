# Makefile - builds the four TPC-SPLIT apps from tpc_split.c, on their own,
# without the OS build: TSND.ELF / TRCV.ELF (ARM) and TSND-RV.ELF /
# TRCV-RV.ELF (RISC-V). The senders add -DTPCS_SENDER. The flags are in
# ../elf-app.mk.
#
#   make            # the four apps
#   make clean

include ../elf-app.mk

all: TSND.ELF TRCV.ELF TSND-RV.ELF TRCV-RV.ELF

TSND.ELF: tpc_split.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) -DTPCS_SENDER $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

TRCV.ELF: tpc_split.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

TSND-RV.ELF: tpc_split.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) -DTPCS_SENDER $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

TRCV-RV.ELF: tpc_split.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.ELF *.ELF.full *.elf *.BIN

.PHONY: all clean
