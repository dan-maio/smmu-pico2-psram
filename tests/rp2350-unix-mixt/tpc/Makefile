# Makefile - builds TPC.ELF (ARM) and TPC-RV.ELF (RISC-V) from tpc.c, on
# their own, without the OS build. The flags are in ../elf-app.mk.
#
#   make            # both apps
#   make clean

include ../elf-app.mk

all: TPC.ELF TPC-RV.ELF

TPC.ELF: tpc.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

TPC-RV.ELF: tpc.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.ELF *.ELF.full *.elf *.BIN

.PHONY: all clean
