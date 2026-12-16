# Makefile - the libraries (.LIB) and their test app, without the OS build.
#
# A library is built like an app (../elf-app.mk: one relocatable object,
# -r, libunix and libgcc linked in) but without crt0: it has no main. Its
# global symbols are what it exports; its undefined ones are imported, at
# exec, from the OS (the C++ runtime, malloc, math: ARM root) and from the
# other libraries on the SD card. An app uses them by just calling them:
# the OS finds the .LIB files that define its undefined symbols.
#
# The fixtures are SCL's (SCL-TESTS-shared-new, relocatable-shared/test/
# fixtures-src), unchanged; fmiface/ defines what SCL's test programs give
# them ("main"). Names (8.3): NAME.LIB (ARM), NAME-RV.LIB (RISC-V).
#
#   FMIF   fmiface/          main's symbols (fm_var, fm_info, AA, f, w, ...)
#   MYL1   mylib1/           constructors, printf, log, strcat; imports FMIF
#   MYL2   mylib2/           constructor; imports FMIF
#   PROV   libprov/          prov_value
#   CONS   libcons/          imports PROV
#   C1, C2, CPP3             import each other (a cycle), and FMIF  (ARM)
#   CPPEH  libcppeh/         exceptions, RTTI                       (ARM)
#   EHX    ehx/              catches what CPPEH throws              (ARM)
#   CPPSH  libcppsh/         C++ constructor, vtable, new/delete    (ARM)
#   LIBT.ELF, LIBT-RV.ELF    the test app (libt.c)
#
# The C++ libraries are ARM only: a RISC-V app has no C++ runtime.
#
#   make            # all
#   make clean

ROOT ?= ../../..
include ../elf-app.mk

INC = -Iinclude -Ic1 -Ic2 -Icpp3 -Imylib1 -Imylib2 -Ilibprov -Ilibcons \
      -Ilibcppeh/include -Ilibcppsh/include
# The fixtures are not this project's code: their warnings stay quiet.
FIX = -w
# libunix and libgcc, without crt0.
ARM_LIB_LIBS = $(LIBUNIX)/build-arm/libunix-arm.a $(LIBUNIX)/build-arm/libgcc-app-arm.a
RV_LIB_LIBS  = $(LIBUNIX)/build-rv/libunix-rv.a -lgcc
EH_FLAGS     = -std=gnu++20 -fexceptions -frtti

ARM_C_LIBS  = FMIF.LIB MYL1.LIB MYL2.LIB PROV.LIB CONS.LIB C1.LIB C2.LIB
ARM_CXX_LIBS = CPP3.LIB CPPEH.LIB EHX.LIB CPPSH.LIB
RV_LIBS_ALL = FMIF-RV.LIB MYL1-RV.LIB MYL2-RV.LIB PROV-RV.LIB CONS-RV.LIB

all: $(ARM_C_LIBS) $(ARM_CXX_LIBS) $(RV_LIBS_ALL) LIBT.ELF LIBT-RV.ELF

SRC_FMIF = fmiface/fmiface.c
SRC_MYL1 = mylib1/mylib1.c
SRC_MYL2 = mylib2/mylib2.c
SRC_PROV = libprov/libprov.c
SRC_CONS = libcons/libcons.c
SRC_C1   = c1/c1.c
SRC_C2   = c2/c2.c

# C libraries, both ISAs.
$(ARM_C_LIBS): %.LIB: libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $(FIX) $(INC) $(SRC_$*) $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

$(RV_LIBS_ALL): %-RV.LIB: libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $(FIX) $(INC) $(SRC_$*) $(RV_LIB_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

# C++ libraries, ARM.
CPP3.LIB: cpp3/cpp3.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $(FIX) $(INC) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

CPPSH.LIB: libcppsh/src/cppsh-api.cpp libcppsh/src/widget.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $(FIX) $(INC) $(filter %.cpp,$^) $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

CPPEH.LIB: libcppeh/src/cppeh.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(EH_FLAGS) $(FIX) $(INC) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

EHX.LIB: ehx/ehx-catch.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(EH_FLAGS) $(FIX) $(INC) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

# The test app: an ordinary app (crt0, main).
LIBT.ELF: libt.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

LIBT-RV.ELF: libt.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.LIB *.ELF *.full

.PHONY: all clean
