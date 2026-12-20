# Code-VMEM paged app fixture: one function per 4 KB page, .rodata on its
# own page. Build paged-arm.elf and paged-riscv.elf; seed with shell.sh
# --app or copy to the SD card.
ROOT       ?= ../../..
XPACKS_BIN ?= $(ROOT)/xpacks/.bin
SDK        ?= $(ROOT)/tests/rp2350-unix-lite
LIBUNIX    ?= $(SDK)/libunix

ARM_CC  := $(XPACKS_BIN)/arm-none-eabi-gcc
RV_CC   := $(XPACKS_BIN)/riscv-none-elf-gcc
ARM_OC  := $(XPACKS_BIN)/arm-none-eabi-objcopy
RV_OC   := $(XPACKS_BIN)/riscv-none-elf-objcopy

COMMON  := -Os -ffreestanding -nostdlib -fno-pic -fno-asynchronous-unwind-tables \
           -fno-unwind-tables -falign-functions=4096 -I$(LIBUNIX) -I$(SDK) \
           -r -Wl,--force-group-allocation -T$(CURDIR)/app_elf_paged.ld
ARM_FLAGS := -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
             -mlong-calls $(COMMON)
RV_FLAGS  := -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 \
             -mcmodel=medany -mno-relax -msmall-data-limit=0 $(COMMON)

all: paged-arm.elf paged-riscv.elf

paged-arm.elf: paged.c app_elf_paged.ld $(LIBUNIX)/unix.h $(SDK)/unix_abi.h
	$(ARM_CC) $(ARM_FLAGS) paged.c -o $@

paged-riscv.elf: paged.c app_elf_paged.ld $(LIBUNIX)/unix.h $(SDK)/unix_abi.h
	$(RV_CC) $(RV_FLAGS) paged.c -o $@

clean:
	rm -f paged-arm.elf paged-riscv.elf
