# Code-VMEM paged app fixtures: page-separated RX pages and .rodata on its
# own page. paged-*.elf define app_entry directly (fast minimal probe);
# paged-main-*.elf are normal libunix/main() apps with crt0 compiled for the
# page-separated layout. Seed with shell.sh --app or copy to the SD card.
ROOT       ?= ../../..
XPACKS_BIN ?= $(ROOT)/xpacks/.bin
SDK        ?= $(ROOT)/tests/rp2350-unix-lite
LIBUNIX    ?= $(SDK)/libunix

ARM_CC  := $(XPACKS_BIN)/arm-none-eabi-gcc
RV_CC   := $(XPACKS_BIN)/riscv-none-elf-gcc
ARM_OC  := $(XPACKS_BIN)/arm-none-eabi-objcopy
RV_OC   := $(XPACKS_BIN)/riscv-none-elf-objcopy

# -O2 (not -Os): GCC ignores -falign-functions under -Os, and the paged
# loader needs every function to start on a 4 KB page boundary so no
# instruction fetch crosses into an unloaded page.
COMMON  := -O2 -ffreestanding -nostdlib -fno-pic -fno-asynchronous-unwind-tables \
           -fno-unwind-tables -fno-tree-loop-distribute-patterns \
           -ffunction-sections -falign-functions=4096 \
           -I$(LIBUNIX) -I$(SDK) \
           -r -Wl,--force-group-allocation -Wl,--gc-sections -Wl,-u,app_entry \
           -T$(CURDIR)/app_elf_paged.ld
ARM_ARCH := -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
            -mlong-calls
RV_ARCH  := -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 \
            -mcmodel=medany -mno-relax -msmall-data-limit=0
ARM_FLAGS := $(ARM_ARCH) $(COMMON)
RV_FLAGS  := $(RV_ARCH) $(COMMON)

PAGED_BUILD := build
ARM_LIB_OBJS := $(addprefix $(PAGED_BUILD)/arm/,$(patsubst %.c,%.o,crt0.c sys.c stdio.c string.c))
RV_LIB_OBJS  := $(addprefix $(PAGED_BUILD)/rv/,$(patsubst %.c,%.o,crt0.c sys.c stdio.c string.c))
ARM_LIBGCC := $(shell $(ARM_CC) $(ARM_ARCH) -print-libgcc-file-name)
RV_LIBGCC  := $(shell $(RV_CC) $(RV_ARCH) -print-libgcc-file-name)

all: paged-arm.elf paged-riscv.elf paged-main-arm.elf paged-main-riscv.elf

$(PAGED_BUILD)/arm $(PAGED_BUILD)/rv:
	mkdir -p $@

$(PAGED_BUILD)/arm/%.o: $(LIBUNIX)/%.c $(LIBUNIX)/unix.h $(SDK)/unix_abi.h | $(PAGED_BUILD)/arm
	$(ARM_CC) $(ARM_FLAGS) -c $< -o $@

$(PAGED_BUILD)/rv/%.o: $(LIBUNIX)/%.c $(LIBUNIX)/unix.h $(SDK)/unix_abi.h | $(PAGED_BUILD)/rv
	$(RV_CC) $(RV_FLAGS) -c $< -o $@

paged-arm.elf: paged.c app_elf_paged.ld $(LIBUNIX)/unix.h $(SDK)/unix_abi.h
	$(ARM_CC) $(ARM_FLAGS) paged.c -o $@

paged-riscv.elf: paged.c app_elf_paged.ld $(LIBUNIX)/unix.h $(SDK)/unix_abi.h
	$(RV_CC) $(RV_FLAGS) paged.c -o $@

paged-main-arm.elf: paged_main.c app_elf_paged.ld $(ARM_LIB_OBJS) $(LIBUNIX)/unix.h $(SDK)/unix_abi.h
	$(ARM_CC) $(ARM_FLAGS) paged_main.c $(ARM_LIB_OBJS) $(ARM_LIBGCC) -o $@

paged-main-riscv.elf: paged_main.c app_elf_paged.ld $(RV_LIB_OBJS) $(LIBUNIX)/unix.h $(SDK)/unix_abi.h
	$(RV_CC) $(RV_FLAGS) paged_main.c $(RV_LIB_OBJS) $(RV_LIBGCC) -o $@

clean:
	rm -rf paged-arm.elf paged-riscv.elf paged-main-arm.elf paged-main-riscv.elf $(PAGED_BUILD)
