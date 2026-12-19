# Makefile - builds huge-arm.elf and huge-riscv.elf on their own, without the
# OS build. HUGE is bigger than the PSRAM app area: gen.py writes huge_gen.c
# (8,000 functions and a 128 KB constant table), so its loaded code is over
# 300 KB (306,944 B ARM / 363,616 B RISC-V) and its file over 500 KB. It
# checks every function and table word
# and returns its failed checks. The flags are in ../elf-app.mk.
#
#   make            # huge-arm.elf huge-riscv.elf
#   make clean

include ../elf-app.mk

all: huge-arm.elf huge-riscv.elf

huge_gen.c: gen.py
	python3 gen.py $@

huge-arm.elf: huge.c huge_gen.c libunix
	$(ARM_CC) $(ARM_FLAGS) $(C_FLAGS) huge.c huge_gen.c $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@
	rm -f $@.full

huge-riscv.elf: huge.c huge_gen.c libunix
	$(RV_CC) $(RV_FLAGS) $(C_FLAGS) huge.c huge_gen.c $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
	rm -f $@.full

clean:
	rm -f *.elf *.elf.full huge_gen.c

.PHONY: all clean
