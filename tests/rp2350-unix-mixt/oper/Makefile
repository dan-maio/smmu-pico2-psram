# Makefile - builds OPER.ELF (ARM, hard float) and OPER-RV.ELF (RISC-V,
# soft float) from oper.cpp (C++), on their own, without the OS build.
# The flags are in ../elf-app.mk.
#
#   make            # both apps
#   make clean

include ../elf-app.mk

all: OPER.ELF OPER-RV.ELF

OPER.ELF: oper.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

OPER-RV.ELF: oper.cpp libunix
	$(RV_CXX) $(RV_FLAGS) $(CXX_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.ELF *.ELF.full *.elf *.BIN

.PHONY: all clean
