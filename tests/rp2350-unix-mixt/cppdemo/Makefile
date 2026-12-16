# Makefile - builds CPPDEMO.ELF (ARM) from cppdemo.cpp, on its own, without
# the OS build. An .ELF app is a relocatable object (-r, a partial link): no
# objcopy, no header; the OS loader (scl::reloc) places and links it at exec
# (docs/cpp_apps_design.md). app_elf.ld only merges C++'s many small
# sections into a few (the loader takes at most 48).
#
#   make            # CPPDEMO.ELF
#   make clean

ROOT       ?= ../../..
XPACKS_BIN ?= $(ROOT)/xpacks/.bin
SDK        ?= $(ROOT)/tests/rp2350-unix-lite

ARM_CXX     = $(XPACKS_BIN)/arm-none-eabi-g++
ARM_OBJCOPY = $(XPACKS_BIN)/arm-none-eabi-objcopy

# Strip what the OS loader does not use: the symbols no relocation names
# (local function names, ...) and the .comment / .ARM.attributes notes.
# The undefined imports, app_entry and every symbol a relocation uses stay.
STRIP_FLAGS = --strip-unneeded -R .comment -R .ARM.attributes

# C++ with globals, constructors, new/delete, virtual functions and guarded
# statics: the OS provides that runtime. Still no exceptions and no RTTI
# (step 1). -mlong-calls: calls into the OS go through a 32-bit address.
# -fno-pic: the loader relocates the code to its slot.
ARM_FLAGS = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
            -Os -ffreestanding -nostdlib -fno-pic -mlong-calls -std=gnu++20 \
            -Wall -Wextra -fno-exceptions -fno-rtti -I$(SDK) \
            -r -Wl,--force-group-allocation -T$(SDK)/apps/app_elf.ld

all: CPPDEMO.ELF

CPPDEMO.ELF: cppdemo.cpp
	$(ARM_CXX) $(ARM_FLAGS) $< -o $@.full
	$(ARM_OBJCOPY) $(STRIP_FLAGS) $@.full $@
	rm -f $@.full

clean:
	rm -f *.ELF *.ELF.full

.PHONY: all clean
