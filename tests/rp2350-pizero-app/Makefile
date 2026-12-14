# Real-application smmu suite on the Pi-Zero RP2350B (16 MB flash, 8 MB PSRAM).
#
#   make                         build (4 KB pages, 150 MHz)
#   make PAGE_SHIFT=10           build (1 KB pages, 150 MHz)
#   make SYS_KHZ=250000          build (4 KB pages, 250 MHz)
#   ./run.sh [elf]               flash with OpenOCD and run

UOS_TESTS ?= /home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii/tests
UOS_BUILD ?= $(UOS_TESTS)/build/cortexm-pico2-pizero-cmake-gcc-debug
PICO2     := $(UOS_TESTS)/platforms/cortexm-pico2
DEVICE    := $(UOS_BUILD)/xpacks/@micro-os-plus/micro-os-plus-iii-devices-rp2xxx/soc/rp2350

ROOT   := ../..
SMMU   := $(ROOT)/smmu
COMMON := ../common

CROSS ?= arm-none-eabi-
CC    := $(CROSS)gcc
CXX   := $(CROSS)g++
SIZE  := $(CROSS)size

SYS_KHZ    ?= 150000
PAGE_SHIFT ?= 12
ifeq ($(PAGE_SHIFT),10)
FRAMES_KB  ?= 160
else
FRAMES_KB  ?= 192
endif
BUILD      := build-p$(PAGE_SHIFT)-$(SYS_KHZ)
ELF        := $(BUILD)/smmu-app.elf

ARCH := -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
DEFS := -DHW_BUILD -D__ARM_ARCH_8M_MAIN__ -DPICO2_RAM_EXEC=1 \
        -DPICO2_PSRAM_CS_PIN=47 -DPICO2_UART_TX_PIN=0 -DPICO2_UART_RX_PIN=1 \
        -DPICO2_LED_PIN=5 -DPICO2_SYS_CLK_KHZ=$(SYS_KHZ) \
        -DPAGE_SHIFT=$(PAGE_SHIFT) -DFRAMES_KB=$(FRAMES_KB) $(EXTRA_DEFS)
INCS := -I$(PICO2)/include -I$(DEVICE)/include -I$(DEVICE)/include/cmsis \
        -I$(SMMU)/include -I.
OPT  := $(ARCH) $(DEFS) $(INCS) -O2 -g3 -ffunction-sections -fdata-sections \
        -fsigned-char -Wall -Wextra
CXXFLAGS := $(OPT) -std=c++20 -fno-exceptions -fno-rtti -fno-use-cxa-atexit
CFLAGS   := $(OPT) -std=gnu11 -Wno-unused-parameter
ASFLAGS  := $(OPT) -x assembler-with-cpp
LDFLAGS  := $(ARCH) -nostartfiles -Wl,--gc-sections -Wl,-Map,$(BUILD)/smmu-app.map \
            -Tapp-ram.ld --specs=nano.specs --specs=nosys.specs \
            -Wl,--no-warn-rwx-segments

BOARD_SRCS := $(PICO2)/src/boot.S $(PICO2)/src/interrupt-vectors.S \
              $(PICO2)/src/clocks.cpp $(PICO2)/src/init-fini-stubs.c \
              $(PICO2)/src/led.cpp $(PICO2)/glue/uart.cpp $(PICO2)/glue/psram.cpp \
              $(DEVICE)/src/system_rp2350.c
SMMU_SRCS  := smmu-core.c smmu-emulate.c smmu-mpu.c smmu-backend-memory.c \
              smmu-fault-m33.S
APP_SRCS   := main.c app-compositor.c app-telemetry.c app-synth.c platform.cpp

OBJS := $(addprefix $(BUILD)/board/,$(addsuffix .o,$(notdir $(BOARD_SRCS)))) \
        $(addprefix $(BUILD)/,$(addsuffix .o,$(SMMU_SRCS) $(APP_SRCS))) \
        $(BUILD)/pack.o

vpath %.S   $(PICO2)/src $(SMMU)/src
vpath %.cpp $(PICO2)/src $(PICO2)/glue .
vpath %.c   $(PICO2)/src $(DEVICE)/src $(SMMU)/src .

HDRS := $(wildcard $(SMMU)/include/smmu/*.h) $(SMMU)/src/smmu-internal.h app.h

all: $(ELF)

$(BUILD)/board/%.S.o: %.S | $(BUILD)/board
	$(CC) $(ASFLAGS) -c $< -o $@
$(BUILD)/board/%.cpp.o: %.cpp | $(BUILD)/board
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/board/%.c.o: %.c | $(BUILD)/board
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.S.o: %.S | $(BUILD)
	$(CC) $(ASFLAGS) -c $< -o $@
$(BUILD)/%.cpp.o: %.cpp $(HDRS) | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/%.c.o: %.c $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/app-pack.bin: mkapppack.py | $(BUILD)
	python3 -I $< $@
$(BUILD)/pack.o: $(COMMON)/pack.S $(BUILD)/app-pack.bin
	$(CC) $(ASFLAGS) -DPACK_FILE='"$(BUILD)/app-pack.bin"' -c $< -o $@

$(ELF): $(OBJS) app-ram.ld
	$(CXX) $(OBJS) $(LDFLAGS) -o $@
	$(SIZE) -A $@ | grep -E "image|bss|heap|stack|asset|Total"

$(BUILD) $(BUILD)/board:
	mkdir -p $@

clean:
	rm -rf build-p*

.PHONY: all clean
