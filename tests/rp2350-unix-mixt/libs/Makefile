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
#   c1, c2, cpp3             import each other (a cycle), and fmif
#   cppeh  libcppeh/         exceptions, RTTI
#   ehx    ehx/              catches what cppeh throws
#   cppsh  libcppsh/         C++ constructor, vtable, new/delete
#   m      m/                sinf, cosf, logf, sqrtf, log from libm, for
#                            guest apps (the OS gives them to native ones)
#   libc   libc/             all of newlib-nano's libc, its allocator and
#                            system calls from the OS (libc/sys.c)
#   shp    shared/shp.cpp    C++, shared by sa and sb
#   shq    shared/shq.cpp    C++, imports from shp
#   shc    shared/shc.c      C, an initialised global
#   cbk    cbk/cbk.c         imports from the app and from shc: linked
#                            with the app (the others are shared)
#   alt1, alt2  alt/         the same function, two answers (exec -l)
#
# The test apps (check.h: each returns its failed checks):
#   myl-fmif-myl1-myl2-{arm,riscv}.elf   myl.c
#   pc-prov-cons-{arm,riscv}.elf         pc.c
#   cyc-fmif-c1-c2-cpp3-{arm,riscv}.elf  cyc.c
#   eh-cppeh-ehx-{arm,riscv}.elf         eh.c
#   sh-cppsh-{arm,riscv}.elf             sh.c
#   sa-{arm,riscv}.elf           sa.cpp  (C++ app, two C++ libraries)
#   sb-{arm,riscv}.elf           sb.cpp  (C++ app, shp and a C library)
#   cb-{arm,riscv}.elf           cb.c    (a library importing from the app)
#   shx-{arm,riscv}.elf          shx.c   (SMMU fixed-VA shared shc, per-process state)
#   nl-{arm,riscv}.elf           nl.c    (newlib, without libunix)
#   alt-{arm,riscv}.elf          alt.c   (returns 1 or 2: alt1 or alt2 linked)
#
# Every library and test app is built for both ISAs. The C++ runtime is the
# OS's (native apps) or the guest supervisor's (arm_sup, rv_sup). RISC-V
# exceptions unwind with DWARF frame tables: a library or app built with
# exceptions links crtbegin-rv.o first and crtend-rv.o last, with
# app_elf_eh.ld, so it registers its tables from a constructor.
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
RV_LIB_LIBS  = $(LIBUNIX)/build-rv/libunix-rv.a $(LIBUNIX)/build-rv/libgcc-app-rv.a
EH_FLAGS     = -std=gnu++20 -fexceptions -frtti
# RISC-V with exceptions: keep the frame tables (app_elf_eh.ld), and
# register them (crtbegin-rv.o first, crtend-rv.o last).
RV_EH_FLAGS  = $(subst app_elf.ld,app_elf_eh.ld,$(RV_FLAGS)) $(EH_FLAGS)
RV_CRTBEGIN  = $(LIBUNIX)/build-rv/crtbegin-rv.o
RV_CRTEND    = $(LIBUNIX)/build-rv/crtend-rv.o
# The C++ test apps, RISC-V: libgcc without the unwinder too.
RV_CXX_LIBS  = $(LIBUNIX)/build-rv/crt0-rv.o $(RV_LIB_LIBS)
# A library exports only what its own sources define: the names libunix
# and libgcc define (linked in, private) are made local, or a library
# would answer another one's (or an app's) import of printf, memset, ...
ARM_NM       = $(XPACKS_BIN)/arm-none-eabi-nm
RV_NM        = $(XPACKS_BIN)/riscv-none-elf-nm
ARM_LIB_STRIP = $(ARM_STRIP) --localize-symbols=loc-arm.txt
# crtbegin-rv.o's __dso_handle is the library's own (each module has one).
RV_LIB_STRIP  = $(RV_STRIP) --localize-symbols=loc-riscv.txt --localize-symbol=__dso_handle

C_LIBS       = fmif myl1 myl2 prov cons shc cbk c1 c2 alt1 alt2
ARM_C_LIBS   = $(addsuffix -arm.lib,$(C_LIBS))
M_LIBS       = m-arm.lib m-riscv.lib
M_SYMS       = -u sinf -u cosf -u logf -u sqrtf -u log
CXX_LIBS     = cpp3 cppsh shp shq
EH_LIBS      = cppeh ehx
ARM_CXX_LIBS = $(addsuffix -arm.lib,$(CXX_LIBS) $(EH_LIBS))
RV_C_LIBS    = $(addsuffix -riscv.lib,$(C_LIBS))
RV_CXX_LIBS_ = $(addsuffix -riscv.lib,$(CXX_LIBS))
RV_EH_LIBS   = $(addsuffix -riscv.lib,$(EH_LIBS))
C_TESTS      = myl-fmif-myl1-myl2 pc-prov-cons cyc-fmif-c1-c2-cpp3 eh-cppeh-ehx sh-cppsh cb shx alt
CXX_TESTS    = sa sb
ARM_TESTS    = $(addsuffix -arm.elf,$(C_TESTS))
ARM_CXX_TESTS = $(addsuffix -arm.elf,$(CXX_TESTS))
RV_TESTS     = $(addsuffix -riscv.elf,$(C_TESTS))
RV_CXX_TESTS = $(addsuffix -riscv.elf,$(CXX_TESTS))

all: $(ARM_C_LIBS) $(ARM_CXX_LIBS) $(RV_C_LIBS) $(RV_CXX_LIBS_) $(RV_EH_LIBS) $(M_LIBS) \
     libc-arm.lib libc-riscv.lib $(ARM_TESTS) $(ARM_CXX_TESTS) $(RV_TESTS) $(RV_CXX_TESTS) \
     nl-arm.elf nl-riscv.elf

SRC_fmif = fmiface/fmiface.c
SRC_myl1 = mylib1/mylib1.c
SRC_myl2 = mylib2/mylib2.c
SRC_prov = libprov/libprov.c
SRC_cons = libcons/libcons.c
SRC_c1   = c1/c1.c
SRC_c2   = c2/c2.c
SRC_shc  = shared/shc.c
SRC_cbk  = cbk/cbk.c
SRC_alt1 = alt/alt1.c
SRC_alt2 = alt/alt2.c

# The names the support code defines (ARM_LIB_STRIP, RV_LIB_STRIP).
loc-arm.txt: libunix
	$(ARM_NM) -g --defined-only $(ARM_LIB_LIBS) 2>/dev/null | awk 'NF == 3 { print $$3 }' | sort -u > $@

loc-riscv.txt: libunix
	$(RV_NM) -g --defined-only $(RV_LIB_LIBS) 2>/dev/null | awk 'NF == 3 { print $$3 }' | sort -u > $@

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
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $(M_SYMS) $< -lm $(LIBUNIX)/build-rv/libgcc-app-rv.a -o $@.full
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

# The same, RISC-V: its calls reach any address (auipc pairs), so nothing
# is renamed: its malloc, free, calloc, realloc and __errno are imports,
# from the OS (RISC-V root) or rv_sup (a guest on the ARM root).
RV_AR       = $(XPACKS_BIN)/riscv-none-elf-ar
NL_RV_A     = $(shell $(RV_CC) $(RV_FLAGS) -print-file-name=libc_nano.a)

libc-riscv.lib: libc/sys.c libunix
	rm -rf libc-rv.tmp && mkdir libc-rv.tmp
	cd libc-rv.tmp && $(abspath $(RV_AR)) x $(NL_RV_A) && rm -f $(NL_DROP:%=libc_a-%.o)
	$(RV_CC) -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 -nostdlib -r \
	  libc-rv.tmp/*.o -o libc-rv.tmp/newlib.o
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) -I$(SDK) libc/sys.c libc-rv.tmp/newlib.o \
	  $(LIBUNIX)/build-rv/libgcc-app-rv.a -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -rf $@.full libc-rv.tmp

# C++ libraries, both ISAs.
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

SRC_shp   = shared/shp.cpp
SRC_shq   = shared/shq.cpp
SRC_cpp3  = cpp3/cpp3.cpp
SRC_cppsh = libcppsh/src/cppsh-api.cpp libcppsh/src/widget.cpp
SRC_cppeh = libcppeh/src/cppeh.cpp
SRC_ehx   = ehx/ehx-catch.cpp

$(RV_CXX_LIBS_): %-riscv.lib: libunix loc-riscv.txt
	$(RV_CXX) $(RV_FLAGS) $(CXX_FLAGS) $(FIX) $(INC) $(SRC_$*) $(RV_LIB_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_LIB_STRIP) $@.full $@
	rm -f $@.full

$(RV_EH_LIBS): %-riscv.lib: libunix loc-riscv.txt
	$(RV_CXX) $(RV_EH_FLAGS) $(FIX) $(INC) $(RV_CRTBEGIN) $(SRC_$*) $(RV_LIB_LIBS) $(RV_CRTEND) -o $@.full
	$(RV_OBJCOPY) $(RV_LIB_STRIP) $@.full $@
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

$(RV_CXX_TESTS): %-riscv.elf: check.h libunix
	$(RV_CXX) $(RV_FLAGS) $(CXX_FLAGS) $(firstword $(subst -, ,$*)).cpp $(RV_CXX_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

nl-riscv.elf: nl.c libunix
	$(RV_CC) $(filter-out -ffreestanding,$(RV_FLAGS)) $(C_FLAGS) $< \
	  $(LIBUNIX)/build-rv/crt0-rv.o $(LIBUNIX)/build-rv/libgcc-app-rv.a -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -rf *.lib *.elf *.full libc.tmp libc-rv.tmp loc-*.txt

.PHONY: all clean
