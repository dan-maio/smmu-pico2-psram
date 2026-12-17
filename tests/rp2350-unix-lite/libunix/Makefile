# Makefile - builds libunix for .ELF apps, for both ISAs:
#
#   build-arm/  crt0-arm.o, libunix-arm.a, libgcc-app-arm.a
#   build-rv/   crt0-rv.o,  libunix-rv.a, libgcc-app-rv.a,
#               crtbegin-rv.o, crtend-rv.o
#
#   - crt0: the start (app_entry), which calls main (argc, argv);
#   - libunix: printf, string functions, the calls into the OS;
#   - libgcc-app-arm.a: ARM libgcc without its unwinder (unwind-arm.o,
#     libunwind.o, pr-support.o, unwind-c.o). The OS has the one unwinder
#     and exports it; with the full libgcc, a C++ app with exceptions would
#     carry a second copy (about 10 KB).
#   - libgcc-app-rv.a: the same for RISC-V (unwind-dw2.o, unwind-dw2-fde.o,
#     unwind-sjlj.o, unwind-c.o): the OS (RISC-V root) or rv_sup (ARM root)
#     has the one DWARF unwinder.
#   - crtbegin-rv.o / crtend-rv.o: the toolchain's, for a RISC-V C++ app or
#     library with exceptions: first and last in its link, they register
#     its frame tables (.eh_frame) with that unwinder from a constructor
#     and end them (../apps/app_elf_eh.ld keeps .eh_frame).
#
# An app links them into its -r object:
#
#   arm-none-eabi-gcc ... -r ... app.o $(LIBUNIX)/build-arm/crt0-arm.o \
#       $(LIBUNIX)/build-arm/libunix-arm.a $(LIBUNIX)/build-arm/libgcc-app-arm.a
#   riscv-none-elf-gcc ... -r ... app.o $(LIBUNIX)/build-rv/crt0-rv.o \
#       $(LIBUNIX)/build-rv/libunix-rv.a -lgcc
#
#   make            # both ISAs
#   make arm | rv   # one
#   make clean

ROOT       ?= ../../..
XPACKS_BIN ?= $(ROOT)/xpacks/.bin
ARM_CC      = $(XPACKS_BIN)/arm-none-eabi-gcc
ARM_AR      = $(XPACKS_BIN)/arm-none-eabi-ar
RV_CC       = $(XPACKS_BIN)/riscv-none-elf-gcc
RV_AR       = $(XPACKS_BIN)/riscv-none-elf-ar
ARM_OUT    ?= build-arm
RV_OUT     ?= build-rv

# As the apps: plain code (the OS loader relocates it), no libc.
# -fno-tree-loop-distribute-patterns: memcpy must not become a call to
# memcpy.
COMMON    = -Os -ffreestanding -nostdlib -fno-pic -std=gnu11 -Wall -Wextra \
            -fno-tree-loop-distribute-patterns
ARM_FLAGS = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
            -mlong-calls $(COMMON)
# RISC-V (Hazard3, no FPU): -mcmodel=medany = PC-relative addressing (the
# code runs wherever the OS puts it); -mno-relax = no linker relaxation
# (the loader does not relax); -msmall-data-limit=0 = no gp-relative
# small data (apps do not own gp); no unwind tables (no .eh_frame).
RV_FLAGS  = -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 \
            -mcmodel=medany -mno-relax -msmall-data-limit=0 \
            -fno-asynchronous-unwind-tables -fno-unwind-tables $(COMMON)

LIB_SRC = sys.c stdio.c string.c

all: arm rv
arm: $(ARM_OUT)/crt0-arm.o $(ARM_OUT)/libunix-arm.a $(ARM_OUT)/libgcc-app-arm.a
rv:  $(RV_OUT)/crt0-rv.o $(RV_OUT)/libunix-rv.a $(RV_OUT)/libgcc-app-rv.a \
     $(RV_OUT)/crtbegin-rv.o $(RV_OUT)/crtend-rv.o

# ---- ARM ----
LIBGCC = $(shell $(ARM_CC) -mcpu=cortex-m33 -mthumb -mfloat-abi=hard \
                 -mfpu=fpv5-sp-d16 -print-libgcc-file-name)
LIBGCC_UNWIND = unwind-arm.o libunwind.o pr-support.o unwind-c.o

$(ARM_OUT)/libgcc-app-arm.a: $(LIBGCC) | $(ARM_OUT)
	install -m 644 $< $@ # the xPack file is read-only
	$(ARM_AR) d $@ $(LIBGCC_UNWIND)

$(ARM_OUT)/%.o: %.c unix.h ../unix_abi.h | $(ARM_OUT)
	$(ARM_CC) $(ARM_FLAGS) -c $< -o $@

$(ARM_OUT)/crt0-arm.o: crt0.c unix.h ../unix_abi.h | $(ARM_OUT)
	$(ARM_CC) $(ARM_FLAGS) -c $< -o $@

$(ARM_OUT)/libunix-arm.a: $(LIB_SRC:%.c=$(ARM_OUT)/%.o)
	rm -f $@
	$(ARM_AR) rcs $@ $^

# ---- RISC-V ----
RV_ARCH      = -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32
RV_LIBGCC    = $(shell $(RV_CC) $(RV_ARCH) -print-libgcc-file-name)
RV_LIBGCC_UNWIND = unwind-dw2.o unwind-dw2-fde.o unwind-sjlj.o unwind-c.o

$(RV_OUT)/libgcc-app-rv.a: $(RV_LIBGCC) | $(RV_OUT)
	install -m 644 $< $@
	$(RV_AR) d $@ $(RV_LIBGCC_UNWIND)

$(RV_OUT)/crtbegin-rv.o $(RV_OUT)/crtend-rv.o: $(RV_OUT)/crt%-rv.o: | $(RV_OUT)
	install -m 644 $(shell $(RV_CC) $(RV_ARCH) -print-file-name=crt$*.o) $@

$(RV_OUT)/%.o: %.c unix.h ../unix_abi.h | $(RV_OUT)
	$(RV_CC) $(RV_FLAGS) -c $< -o $@

$(RV_OUT)/crt0-rv.o: crt0.c unix.h ../unix_abi.h | $(RV_OUT)
	$(RV_CC) $(RV_FLAGS) -c $< -o $@

$(RV_OUT)/libunix-rv.a: $(LIB_SRC:%.c=$(RV_OUT)/%.o)
	rm -f $@
	$(RV_AR) rcs $@ $^

$(ARM_OUT) $(RV_OUT):
	mkdir -p $@

clean:
	rm -rf $(ARM_OUT) $(RV_OUT)

.PHONY: all arm rv clean
