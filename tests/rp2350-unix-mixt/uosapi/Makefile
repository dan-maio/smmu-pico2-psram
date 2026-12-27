# Makefile - builds uosapi-arm.elf and uosapi-riscv.elf: an app that uses the
# µOS++ API (cmsis-plus/rtos/os.h, os-c-api.h), linked at exec against the
# kernel's generated µOS++ export table. Native: each on its own root.
#
#   make            # the app
#   make clean

include ../elf-app.mk

UOSAPI_FLAGS = -std=gnu++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics

all: uosapi-arm.elf uosapi-riscv.elf

# The µOS++ headers come with the kernel's packages (build/xpacks).
ifeq ($(wildcard $(UOS_PKGS)/micro-os-plus-iii/include),)
$(error µOS++ headers not found in $(UOS_PKGS): run scripts/clone-deps.sh (shell.sh does))
endif

uosapi-arm.elf: uosapi.cpp libunix
	$(ARM_CXX) $(ARM_UOS_APP_FLAGS) $(UOSAPI_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

uosapi-riscv.elf: uosapi.cpp libunix
	$(RV_CXX) $(RV_UOS_APP_FLAGS) $(UOSAPI_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
