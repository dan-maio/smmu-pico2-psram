# Makefile - builds cppdemo-arm.elf (ARM) from cppdemo.cpp, on its own, without
# the OS build: C++ with global objects, new / delete, virtual functions
# and function-local statics. The C++ runtime (new, atexit, guards) is in
# the OS (docs/cpp_apps_design.md), so this app is ARM only and runs
# natively on the ARM root. The common flags are in ../elf-app.mk.
#
#   make            # cppdemo-arm.elf
#   make clean

include ../elf-app.mk

# Unlike ../elf-app.mk's CXX_FLAGS: guarded statics and __aeabi_atexit,
# both given by the OS.
CPPDEMO_FLAGS = -std=gnu++20 -fno-exceptions -fno-rtti

all: cppdemo-arm.elf

cppdemo-arm.elf: cppdemo.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CPPDEMO_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
