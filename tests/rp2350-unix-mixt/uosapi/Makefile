# Makefile - builds uosapi-arm.elf (ARM): an app that uses the µOS++ API
# (cmsis-plus/rtos/os.h, os-c-api.h), linked at exec against the kernel's
# generated µOS++ export table. Native on the ARM root only.
#
#   make            # the app
#   make clean

include ../elf-app.mk

UOSAPI_FLAGS = -std=gnu++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics

all: uosapi-arm.elf

# The µOS++ headers come with the kernel's packages (build/xpacks).
ifeq ($(wildcard $(UOS_PKGS)/micro-os-plus-iii/include),)
$(error µOS++ headers not found in $(UOS_PKGS): run scripts/clone-deps.sh (shell.sh does))
endif

uosapi-arm.elf: uosapi.cpp libunix
	$(ARM_CXX) $(ARM_UOS_APP_FLAGS) $(UOSAPI_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
