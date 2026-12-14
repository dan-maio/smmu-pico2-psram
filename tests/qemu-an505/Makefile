# smmu tests on QEMU mps2-an505.
#
#   make            build and run (4 KB pages)
#   make PAGE_SHIFT=10 run
#   make clean

ROOT     := ../..
SMMU     := $(ROOT)/smmu
COMMON   := ../common
PAGE_SHIFT ?= 12
FRAMES_KB  ?= 128
BUILD    := build-p$(PAGE_SHIFT)

CC       := arm-none-eabi-gcc
ARCH     := -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
CFLAGS   := $(ARCH) -O2 -g3 -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
            -ffunction-sections -fdata-sections \
            -I$(SMMU)/include -I$(COMMON) \
            -DPAGE_SHIFT=$(PAGE_SHIFT) -DFRAMES_KB=$(FRAMES_KB)
ASFLAGS  := $(ARCH) -g -x assembler-with-cpp -I$(SMMU)/include
LDFLAGS  := $(ARCH) -nostartfiles --specs=nano.specs --specs=nosys.specs \
            -Tan505.ld -Wl,--gc-sections -Wl,-Map=$(BUILD)/test.map

SRCS_C   := $(SMMU)/src/smmu-core.c $(SMMU)/src/smmu-emulate.c \
            $(SMMU)/src/smmu-mpu.c $(SMMU)/src/smmu-backend-memory.c \
            $(COMMON)/test-insn.c $(COMMON)/test-api.c \
            $(COMMON)/scenario-assets.c $(COMMON)/scenario-bigdata.c \
            $(COMMON)/test-util.c main.c semihost.c
SRCS_S   := $(SMMU)/src/smmu-fault-m33.S startup.S

OBJS     := $(addprefix $(BUILD)/,$(notdir $(SRCS_C:.c=.o) $(SRCS_S:.S=.o))) \
            $(BUILD)/pack.o
vpath %.c $(SMMU)/src $(COMMON) .
vpath %.S $(SMMU)/src .

QEMU     := qemu-system-arm -machine mps2-an505 -nographic -monitor none \
            -semihosting-config enable=on,target=native

all: run

$(BUILD):
	mkdir -p $@

$(BUILD)/pack.bin: $(ROOT)/tools/mkpack.py | $(BUILD)
	python3 -I $< $@

$(BUILD)/pack.o: $(COMMON)/pack.S $(BUILD)/pack.bin
	$(CC) $(ASFLAGS) -DPACK_FILE='"$(BUILD)/pack.bin"' -c $< -o $@

$(BUILD)/%.o: %.c $(wildcard $(SMMU)/include/smmu/*.h) $(SMMU)/src/smmu-internal.h $(COMMON)/test.h | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.S | $(BUILD)
	$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD)/test.elf: $(OBJS) an505.ld
	$(CC) $(LDFLAGS) $(OBJS) -o $@
	arm-none-eabi-size $@

run: $(BUILD)/test.elf
	timeout 300 $(QEMU) -kernel $<

clean:
	rm -rf build-p*

.PHONY: all run clean
