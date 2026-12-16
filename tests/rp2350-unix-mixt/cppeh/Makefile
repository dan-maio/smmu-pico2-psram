# Makefile - builds cppeh-arm.elf (ARM) from cppeh.cpp: an .ELF app with C++
# exceptions and RTTI (docs/cpp_apps_design.md, step 2). The unwinder and
# the __cxa_* runtime are in the OS, so this app is ARM only and runs
# natively on the ARM root. The common flags are in ../elf-app.mk.
#
#   make            # cppeh-arm.elf
#   make clean

include ../elf-app.mk

CPPEH_FLAGS = -std=gnu++20 -fexceptions -frtti

all: cppeh-arm.elf

cppeh-arm.elf: cppeh.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CPPEH_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
