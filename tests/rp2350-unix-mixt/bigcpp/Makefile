# Makefile - bigcpp: a realistic C++ app and its three shared C++
# libraries, both ISAs, without the OS build (flags: ../elf-app.mk).
#
#   bigcpp-arm.elf  bigcpp-riscv.elf     the app (main.cpp ... num.cpp)
#   bcsha-*.lib  bclz-*.lib  bcmath-*.lib  the libraries (lib/)
#
# All stay on the SD card; at exec the OS links the app and the libraries
# it imports from into flash and runs them there.
#
#   make            # all
#   make clean

ROOT ?= ../../..
include ../elf-app.mk

APP_SRC = main.cpp scripts.cpp interp.cpp data.cpp text.cpp num.cpp
LIBS    = bcsha bclz bcmath
HDRS    = bc.h bigcpp.h containers.h
OPT     = -O2

ARM_LIB_LIBS = $(LIBUNIX)/build-arm/libunix-arm.a $(LIBUNIX)/build-arm/libgcc-app-arm.a
RV_LIB_LIBS  = $(LIBUNIX)/build-rv/libunix-rv.a $(LIBUNIX)/build-rv/libgcc-app-rv.a
RV_APP_LIBS  = $(LIBUNIX)/build-rv/crt0-rv.o $(RV_LIB_LIBS)
# A library exports only its own symbols (libunix's and libgcc's become
# local: another module's printf or memset must not resolve to them).
LOC_ARM = loc-arm.txt
LOC_RV  = loc-riscv.txt

all: bigcpp-arm.elf bigcpp-riscv.elf $(addsuffix -arm.lib,$(LIBS)) $(addsuffix -riscv.lib,$(LIBS))

$(LOC_ARM): libunix
	$(XPACKS_BIN)/arm-none-eabi-nm -g --defined-only $(ARM_LIB_LIBS) 2>/dev/null | awk 'NF == 3 { print $$3 }' | sort -u > $@
$(LOC_RV): libunix
	$(XPACKS_BIN)/riscv-none-elf-nm -g --defined-only $(RV_LIB_LIBS) 2>/dev/null | awk 'NF == 3 { print $$3 }' | sort -u > $@

%-arm.lib: lib/%.cpp bc.h $(LOC_ARM)
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $(OPT) $< $(ARM_LIB_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) --localize-symbols=$(LOC_ARM) $@.full $@
	rm -f $@.full

%-riscv.lib: lib/%.cpp bc.h $(LOC_RV)
	$(RV_CXX) $(RV_FLAGS) $(CXX_FLAGS) $(OPT) $< $(RV_LIB_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) --localize-symbols=$(LOC_RV) $@.full $@
	rm -f $@.full

bigcpp-arm.elf: $(APP_SRC) $(HDRS) libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $(OPT) $(APP_SRC) $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

bigcpp-riscv.elf: $(APP_SRC) $(HDRS) libunix
	$(RV_CXX) $(RV_FLAGS) $(CXX_FLAGS) $(OPT) $(APP_SRC) $(RV_APP_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.lib *.full loc-*.txt

.PHONY: all clean
