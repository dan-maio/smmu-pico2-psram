# Makefile - builds big-arm.elf and big-riscv.elf on their own, without the
# OS build. BIG is a big app: gen.py writes big_gen.c (1,000 functions and a
# 16 KB constant table), so its code is over 24 KB and its file over 40 KB.
# It checks every function and table word and returns its failed checks.
# The flags are in ../elf-app.mk.
#
#   make            # big-arm.elf big-riscv.elf
#   make clean

include ../elf-app.mk

all: big-arm.elf big-riscv.elf

big_gen.c: gen.py
	python3 gen.py $@

big-arm.elf: big.c big_gen.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) big.c big_gen.c $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

big-riscv.elf: big.c big_gen.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) big.c big_gen.c $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full big_gen.c

.PHONY: all clean
