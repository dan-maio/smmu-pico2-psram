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
# them ("main"). Names: name-arm.lib / name-riscv.lib. The older test apps
# list the libraries they use in their name (name-lib1-lib2-arm.elf), for
# the reader only: exec finds the libraries from the symbols, not names.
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
#   libc   libc/             all of newlib-nano's libc, its allocator and
#                            system calls from the OS (libc/sys.c)  (ARM)
#   shp    shared/shp.cpp    C++, shared by sa and sb               (ARM)
#   shq    shared/shq.cpp    C++, imports from shp                  (ARM)
#   shc    shared/shc.c      C, an initialised global
#   cbk    cbk/cbk.c         imports from the app and from shc: linked
#                            with the app (the others are shared)
#
# The test apps (check.h: each returns its failed checks):
#   myl-fmif-myl1-myl2-{arm,riscv}.elf   myl.c
#   pc-prov-cons-{arm,riscv}.elf         pc.c
#   cyc-fmif-c1-c2-cpp3-arm.elf          cyc.c
#   eh-cppeh-ehx-arm.elf                 eh.c
#   sh-cppsh-arm.elf                     sh.c
#   sa-arm.elf                   sa.cpp  (C++ app, two C++ libraries)
#   sb-arm.elf                   sb.cpp  (C++ app, shp and a C library)
#   cb-{arm,riscv}.elf           cb.c    (a library importing from the app)
#   nl-arm.elf                      nl.c    (newlib, without libunix)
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
# A library exports only what its own sources define: the names libunix
# and libgcc define (linked in, private) are made local, or a library
# would answer another one's (or an app's) import of printf, memset, ...
ARM_NM       = $(XPACKS_BIN)/arm-none-eabi-nm
RV_NM        = $(XPACKS_BIN)/riscv-none-elf-nm
RV_LIBGCC    = $(shell $(RV_CC) $(RV_FLAGS) -print-libgcc-file-name)
ARM_LIB_STRIP = $(ARM_STRIP) --localize-symbols=loc-arm.txt
RV_LIB_STRIP  = $(RV_STRIP) --localize-symbols=loc-riscv.txt

C_LIBS       = fmif myl1 myl2 prov cons shc cbk
ARM_C_LIBS   = $(addsuffix -arm.lib,$(C_LIBS) c1 c2)
M_LIBS       = m-arm.lib m-riscv.lib
M_SYMS       = -u sinf -u cosf -u logf -u sqrtf -u log
ARM_CXX_LIBS = cpp3-arm.lib cppeh-arm.lib ehx-arm.lib cppsh-arm.lib shp-arm.lib shq-arm.lib
RV_C_LIBS    = $(addsuffix -riscv.lib,$(C_LIBS))
ARM_TESTS    = myl-fmif-myl1-myl2-arm.elf pc-prov-cons-arm.elf cyc-fmif-c1-c2-cpp3-arm.elf \
               eh-cppeh-ehx-arm.elf sh-cppsh-arm.elf cb-arm.elf
ARM_CXX_TESTS = sa-arm.elf sb-arm.elf
RV_TESTS     = myl-fmif-myl1-myl2-riscv.elf pc-prov-cons-riscv.elf cb-riscv.elf

all: $(ARM_C_LIBS) $(ARM_CXX_LIBS) $(RV_C_LIBS) $(M_LIBS) libc-arm.lib $(ARM_TESTS) $(ARM_CXX_TESTS) nl-arm.elf $(RV_TESTS)

SRC_fmif = fmiface/fmiface.c
SRC_myl1 = mylib1/mylib1.c
SRC_myl2 = mylib2/mylib2.c
SRC_prov = libprov/libprov.c
SRC_cons = libcons/libcons.c
SRC_c1   = c1/c1.c
SRC_c2   = c2/c2.c
SRC_shc  = shared/shc.c
SRC_cbk  = cbk/cbk.c

# The names the support code defines (ARM_LIB_STRIP, RV_LIB_STRIP).
loc-arm.txt: libunix
	$(ARM_NM) -g --defined-only $(ARM_LIB_LIBS) 2>/dev/null | awk 'NF == 3 { print $$3 }' | sort -u > $@

loc-riscv.txt: libunix
	$(RV_NM) -g --defined-only $(LIBUNIX)/build-rv/libunix-rv.a $(RV_LIBGCC) 2>/dev/null \
	  | awk 'NF == 3 { print $$3 }' | sort -u > $@

# C libraries, both ISAs.
$(ARM_C_LIBS): %-arm.lib: libunix loc-arm.txt
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $(FIX) $(INC) $(SRC_$*) $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_LIB_STRIP) $@.full $@
	rm -f $@.full

$(RV_C_LIBS): %-riscv.lib: libunix loc-riscv.txt
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $(FIX) $(INC) $(SRC_$*) $(RV_LIB_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_LIB_STRIP) $@.full $@
	rm -f $@.full

# The math library: libm's functions with their own errno (m/m.c). Only
# the M_SYMS functions stay global: its errno and libm's helpers are its
# own (an app's or newlib's __errno is not this one).
M_KEEP = $(foreach f,$(filter-out -u,$(M_SYMS)),--keep-global-symbol=$(f))
m-arm.lib: m/m.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $(M_SYMS) $< -lm $(LIBUNIX)/build-arm/libgcc-app-arm.a -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $(M_KEEP) $@.full $@
	rm -f $@.full

m-riscv.lib: m/m.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $(M_SYMS) $< -lm -lgcc -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $(M_KEEP) $@.full $@
	rm -f $@.full

# newlib-nano's libc, ARM (libc/sys.c). Every object of libc_nano.a but
# its allocator (the OS's heap is the one heap of a process): those
# objects are left out, and the calls of the rest to malloc, free, calloc
# and realloc go to sys.c (__nl_*), as do its system calls. Its __errno is
# left out too: errno is the OS's (per thread), which the app also gets
# (the OS is looked up first); what newlib writes straight into its own
# struct _reent (ERANGE of strtol, strtod) is not seen by the app. newlib is not
# built with -mlong-calls: calls.sh checks that no short call leaves the
# library (the OS may be more than 16 MB away).
ARM_AR      = $(XPACKS_BIN)/arm-none-eabi-ar
ARM_READELF = $(XPACKS_BIN)/arm-none-eabi-readelf
NL_ARCH     = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
NL_A        = $(shell $(ARM_CC) $(NL_ARCH) -print-file-name=libc_nano.a)
NL_DROP     = malloc calloc realloc mallocr freer callocr reallocr malignr \
              mallinfor mallstatsr malloptr errno
NL_RENAME   = --redefine-sym malloc=__nl_malloc --redefine-sym free=__nl_free \
              --redefine-sym calloc=__nl_calloc --redefine-sym realloc=__nl_realloc \
              --redefine-sym __errno=__nl_errno

libc-arm.lib: libc/sys.c libc/calls.sh libunix
	rm -rf libc.tmp && mkdir libc.tmp
	cd libc.tmp && $(abspath $(ARM_AR)) x $(NL_A) && rm -f $(NL_DROP:%=libc_a-%.o)
	$(ARM_CC) $(NL_ARCH) -nostdlib -r libc.tmp/*.o -o libc.tmp/newlib.o
	$(ARM_OBJCOPY) $(NL_RENAME) libc.tmp/newlib.o
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) -I$(SDK) libc/sys.c libc.tmp/newlib.o \
	  $(LIBUNIX)/build-arm/libgcc-app-arm.a -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -rf $@.full libc.tmp
	./libc/calls.sh $(ARM_READELF) $@

# C++ libraries, ARM.
shp-arm.lib shq-arm.lib: %-arm.lib: shared/%.cpp libunix loc-arm.txt
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_LIB_STRIP) $@.full $@
	rm -f $@.full

cpp3-arm.lib: cpp3/cpp3.cpp libunix loc-arm.txt
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $(FIX) $(INC) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_LIB_STRIP) $@.full $@
	rm -f $@.full

cppsh-arm.lib: libcppsh/src/cppsh-api.cpp libcppsh/src/widget.cpp libunix loc-arm.txt
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $(FIX) $(INC) $(filter %.cpp,$^) $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_LIB_STRIP) $@.full $@
	rm -f $@.full

cppeh-arm.lib: libcppeh/src/cppeh.cpp libunix loc-arm.txt
	$(ARM_CXX) $(ARM_FLAGS) $(EH_FLAGS) $(FIX) $(INC) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_LIB_STRIP) $@.full $@
	rm -f $@.full

ehx-arm.lib: ehx/ehx-catch.cpp libunix loc-arm.txt
	$(ARM_CXX) $(ARM_FLAGS) $(EH_FLAGS) $(FIX) $(INC) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_LIB_STRIP) $@.full $@
	rm -f $@.full

# The test apps: ordinary apps (crt0, main). The source is the first word
# of the name: myl-...-arm.elf is myl.c.
$(ARM_TESTS): %-arm.elf: check.h libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $(firstword $(subst -, ,$*)).c $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

$(ARM_CXX_TESTS): %-arm.elf: check.h libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $(firstword $(subst -, ,$*)).cpp $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

# The newlib app: crt0 only (no libunix: its printf would come first).
nl-arm.elf: nl.c libunix
	$(ARM_CC) $(filter-out -ffreestanding,$(ARM_FLAGS)) $(C_FLAGS) $< \
	  $(LIBUNIX)/build-arm/crt0-arm.o $(LIBUNIX)/build-arm/libgcc-app-arm.a -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

$(RV_TESTS): %-riscv.elf: check.h libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $(firstword $(subst -, ,$*)).c $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -rf *.lib *.elf *.full libc.tmp loc-*.txt

.PHONY: all clean
