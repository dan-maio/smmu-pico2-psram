# Makefile - builds CPPEH.ELF (ARM) from cppeh.cpp: an .ELF app with C++
# exceptions and RTTI (docs/cpp_apps_design.md, step 2). Like cppdemo/,
# a relocatable object (-r) that the OS loader places and links at exec;
# the unwinder and the __cxa_* runtime are in the OS.
#
#   make            # CPPEH.ELF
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

# As cppdemo/, with exceptions and RTTI on (-fexceptions -frtti are GCC's
# defaults for C++; written out to be clear).
ARM_FLAGS = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
            -Os -ffreestanding -nostdlib -fno-pic -mlong-calls -std=gnu++20 \
            -Wall -Wextra -fexceptions -frtti -I$(SDK) \
            -r -Wl,--force-group-allocation -T$(SDK)/apps/app_elf.ld

all: CPPEH.ELF

CPPEH.ELF: cppeh.cpp
	$(ARM_CXX) $(ARM_FLAGS) $< -o $@.full
	$(ARM_OBJCOPY) $(STRIP_FLAGS) $@.full $@
	rm -f $@.full

clean:
	rm -f *.ELF *.ELF.full

.PHONY: all clean
