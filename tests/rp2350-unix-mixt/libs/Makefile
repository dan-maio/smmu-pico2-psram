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
# them ("main"). Names: name-arm.lib / name-riscv.lib; a test app lists the
# libraries it uses: name-lib1-lib2-arm.elf (../elf-app.mk).
#
#   fmif   fmiface/          main's symbols (fm_var, fm_info, AA, f, w, ...)
#   myl1   mylib1/           constructors, printf, log, strcat; imports fmif
#   myl2   mylib2/           constructor; imports fmif
#   prov   libprov/          prov_value
#   cons   libcons/          imports prov
#   c1, c2, cpp3             import each other (a cycle), and fmif  (ARM)
#   cppeh  libcppeh/         exceptions, RTTI                       (ARM)
#   ehx    ehx/              catches what cppeh throws              (ARM)
#   cppsh  libcppsh/         C++ constructor, vtable, new/delete    (ARM)
#   m      m/                sinf, cosf, logf, sqrtf, log from libm, for
#                            guest apps (the OS gives them to native ones)
#
# The test apps (check.h: each returns its failed checks):
#   myl-fmif-myl1-myl2-{arm,riscv}.elf   myl.c
#   pc-prov-cons-{arm,riscv}.elf         pc.c
#   cyc-fmif-c1-c2-cpp3-arm.elf          cyc.c
#   eh-cppeh-ehx-arm.elf                 eh.c
#   sh-cppsh-arm.elf                     sh.c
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

C_LIBS       = fmif myl1 myl2 prov cons
ARM_C_LIBS   = $(addsuffix -arm.lib,$(C_LIBS) c1 c2)
M_LIBS       = m-arm.lib m-riscv.lib
M_SYMS       = -u sinf -u cosf -u logf -u sqrtf -u log
ARM_CXX_LIBS = cpp3-arm.lib cppeh-arm.lib ehx-arm.lib cppsh-arm.lib
RV_C_LIBS    = $(addsuffix -riscv.lib,$(C_LIBS))
ARM_TESTS    = myl-fmif-myl1-myl2-arm.elf pc-prov-cons-arm.elf cyc-fmif-c1-c2-cpp3-arm.elf \
               eh-cppeh-ehx-arm.elf sh-cppsh-arm.elf
RV_TESTS     = myl-fmif-myl1-myl2-riscv.elf pc-prov-cons-riscv.elf

all: $(ARM_C_LIBS) $(ARM_CXX_LIBS) $(RV_C_LIBS) $(M_LIBS) $(ARM_TESTS) $(RV_TESTS)

SRC_fmif = fmiface/fmiface.c
SRC_myl1 = mylib1/mylib1.c
SRC_myl2 = mylib2/mylib2.c
SRC_prov = libprov/libprov.c
SRC_cons = libcons/libcons.c
SRC_c1   = c1/c1.c
SRC_c2   = c2/c2.c

# C libraries, both ISAs.
$(ARM_C_LIBS): %-arm.lib: libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $(FIX) $(INC) $(SRC_$*) $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

$(RV_C_LIBS): %-riscv.lib: libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $(FIX) $(INC) $(SRC_$*) $(RV_LIB_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

# The math library: libm's functions with their own errno (m/m.c).
m-arm.lib: m/m.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $(M_SYMS) $< -lm $(LIBUNIX)/build-arm/libgcc-app-arm.a -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

m-riscv.lib: m/m.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $(M_SYMS) $< -lm -lgcc -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

# C++ libraries, ARM.
cpp3-arm.lib: cpp3/cpp3.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $(FIX) $(INC) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

cppsh-arm.lib: libcppsh/src/cppsh-api.cpp libcppsh/src/widget.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $(FIX) $(INC) $(filter %.cpp,$^) $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

cppeh-arm.lib: libcppeh/src/cppeh.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(EH_FLAGS) $(FIX) $(INC) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

ehx-arm.lib: ehx/ehx-catch.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(EH_FLAGS) $(FIX) $(INC) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

# The test apps: ordinary apps (crt0, main). The source is the first word
# of the name: myl-...-arm.elf is myl.c.
$(ARM_TESTS): %-arm.elf: check.h libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $(firstword $(subst -, ,$*)).c $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

$(RV_TESTS): %-riscv.elf: check.h libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $(firstword $(subst -, ,$*)).c $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.lib *.elf *.full

.PHONY: all clean
