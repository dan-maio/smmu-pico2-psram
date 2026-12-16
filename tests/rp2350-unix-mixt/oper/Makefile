# Makefile - builds oper-arm.elf (ARM, hard float) and oper-riscv.elf (RISC-V,
# soft float) from oper.cpp (C++), on their own, without the OS build.
# The flags are in ../elf-app.mk.
#
#   make            # both apps
#   make clean

include ../elf-app.mk

all: oper-arm.elf oper-riscv.elf

oper-arm.elf: oper.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

oper-riscv.elf: oper.cpp libunix
	$(RV_CXX) $(RV_FLAGS) $(CXX_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
