# Makefile - builds insram-arm.elf and insram-riscv.elf on their own,
# without the OS build. INSRAM declares UNIX_CODE_IN_SRAM: exec loads it
# whole into the SRAM pool; it checks where its code and globals are and
# returns its failed checks. The flags are in ../elf-app.mk.
#
#   make            # insram-arm.elf insram-riscv.elf
#   make clean

include ../elf-app.mk

all: insram-arm.elf insram-riscv.elf

insram-arm.elf: insram.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

insram-riscv.elf: insram.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full

.PHONY: all clean
