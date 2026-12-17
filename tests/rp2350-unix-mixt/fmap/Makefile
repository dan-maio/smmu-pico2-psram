# Makefile - builds fmap-arm.elf and fmap-riscv.elf on their own, without
# the OS build. FMAP reads the data file FMAP.DAT of the flash app store
# with sys_flash_map and sys_flash_mmap and returns its failed checks; the
# boot self-test stores the file and runs both. The flags are in
# ../elf-app.mk.
#
#   make            # fmap-arm.elf fmap-riscv.elf
#   make clean

include ../elf-app.mk

all: fmap-arm.elf fmap-riscv.elf

fmap-arm.elf: fmap.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

fmap-riscv.elf: fmap.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
