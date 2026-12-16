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

ARM_CXX = $(XPACKS_BIN)/arm-none-eabi-g++

# As cppdemo/, with exceptions and RTTI on (-fexceptions -frtti are GCC's
# defaults for C++; written out to be clear).
ARM_FLAGS = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
            -Os -ffreestanding -nostdlib -fno-pic -mlong-calls -std=gnu++20 \
            -Wall -Wextra -fexceptions -frtti -I$(SDK) \
            -r -Wl,--force-group-allocation -T$(SDK)/apps/app_elf.ld

all: CPPEH.ELF

CPPEH.ELF: cppeh.cpp
	$(ARM_CXX) $(ARM_FLAGS) $< -o $@

clean:
	rm -f *.ELF

.PHONY: all clean
