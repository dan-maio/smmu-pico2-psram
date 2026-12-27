# Makefile - builds cppeh-arm.elf and cppeh-riscv.elf from cppeh.cpp: an
# .ELF app with C++ exceptions and RTTI (docs/cpp_apps_design.md, step 2).
# The unwinder and the __cxa_* runtime are in the OS (native) or in the
# guest supervisor (arm_sup, rv_sup). The common flags are in ../elf-app.mk.
#
#   make            # both
#   make clean

include ../elf-app.mk

CPPEH_FLAGS = -std=gnu++20 -fexceptions -frtti

all: cppeh-arm.elf cppeh-riscv.elf

cppeh-arm.elf: cppeh.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CPPEH_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

# RISC-V (a guest on the ARM root, native on the RISC-V root): DWARF frame
# tables, kept (app_elf_eh.ld) and registered from a constructor
# (crtbegin-rv.o first, crtend-rv.o last); libgcc without its unwinder.
cppeh-riscv.elf: cppeh.cpp libunix
	$(RV_CXX) $(subst app_elf.ld,app_elf_eh.ld,$(RV_FLAGS)) $(CPPEH_FLAGS) $(LIBUNIX)/build-rv/crtbegin-rv.o $< \
	  $(LIBUNIX)/build-rv/crt0-rv.o $(LIBUNIX)/build-rv/libunix-rv.a $(LIBUNIX)/build-rv/libgcc-app-rv.a \
	  $(LIBUNIX)/build-rv/crtend-rv.o -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
