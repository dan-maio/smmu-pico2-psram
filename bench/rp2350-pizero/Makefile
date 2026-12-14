# smmu-bench for the Pi-Zero RP2350B (16 MB flash, PSRAM CS on GPIO47).
#
# Reuses, read-only, the board start-up of the µOS++ IIIe SMP tests
# (cortexm-pico2 platform: boot.S, vectors, clocks, UART, PSRAM driver), with
# the same flags as the psram-exec test of the cortexm-pico2-pizero platform:
# RAM-exec image, 150 MHz.
#
#   make                 build build/smmu-bench.elf
#   make SYS_KHZ=250000  build for 250 MHz
#   ./run.sh             flash with OpenOCD and print the results

UOS_TESTS ?= /home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii/tests
UOS_BUILD ?= $(UOS_TESTS)/build/cortexm-pico2-pizero-cmake-gcc-debug
PICO2     := $(UOS_TESTS)/platforms/cortexm-pico2
DEVICE    := $(UOS_BUILD)/xpacks/@micro-os-plus/micro-os-plus-iii-devices-rp2xxx/soc/rp2350

CROSS ?= arm-none-eabi-
CC    := $(CROSS)gcc
CXX   := $(CROSS)g++
SIZE  := $(CROSS)size

SYS_KHZ ?= 150000
BUILD   := build
ELF     := $(BUILD)/smmu-bench.elf

ARCH := -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
DEFS := -DHW_BUILD -D__ARM_ARCH_8M_MAIN__ -DPICO2_RAM_EXEC=1 \
        -DPICO2_PSRAM_CS_PIN=47 -DPICO2_UART_TX_PIN=0 -DPICO2_UART_RX_PIN=1 \
        -DPICO2_LED_PIN=5 -DPICO2_SYS_CLK_KHZ=$(SYS_KHZ)
INCS := -I$(PICO2)/include -I$(DEVICE)/include -I$(DEVICE)/include/cmsis
COMMON := $(ARCH) $(DEFS) $(INCS) -O2 -g3 -ffunction-sections -fdata-sections \
          -fsigned-char -Wall -Wextra
CXXFLAGS := $(COMMON) -std=c++20 -fno-exceptions -fno-rtti -fno-use-cxa-atexit
CFLAGS   := $(COMMON) -std=gnu11
ASFLAGS  := $(COMMON) -x assembler-with-cpp
LDFLAGS  := $(ARCH) -nostartfiles -Wl,--gc-sections -Wl,-Map,$(BUILD)/smmu-bench.map \
            -Tbench-ram.ld --specs=nano.specs -Wl,--no-warn-rwx-segments

# Board sources (read-only), then the benchmark's own.
BOARD_SRCS := $(PICO2)/src/boot.S $(PICO2)/src/interrupt-vectors.S \
              $(PICO2)/src/clocks.cpp $(PICO2)/src/init-fini-stubs.c \
              $(PICO2)/src/led.cpp $(PICO2)/glue/uart.cpp $(PICO2)/glue/psram.cpp \
              $(DEVICE)/src/system_rp2350.c
BENCH_SRCS := main.cpp trap.S

OBJS := $(addprefix $(BUILD)/board/,$(addsuffix .o,$(notdir $(BOARD_SRCS)))) \
        $(addprefix $(BUILD)/,$(addsuffix .o,$(BENCH_SRCS)))

vpath %.S   $(PICO2)/src
vpath %.cpp $(PICO2)/src $(PICO2)/glue
vpath %.c   $(PICO2)/src $(DEVICE)/src

all: $(ELF)

$(BUILD)/board/%.S.o: %.S | $(BUILD)/board
	$(CC) $(ASFLAGS) -c $< -o $@
$(BUILD)/board/%.cpp.o: %.cpp | $(BUILD)/board
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/board/%.c.o: %.c | $(BUILD)/board
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/main.cpp.o: main.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/trap.S.o: trap.S | $(BUILD)
	$(CC) $(ASFLAGS) -c $< -o $@

$(ELF): $(OBJS) bench-ram.ld
	$(CXX) $(OBJS) $(LDFLAGS) -o $@
	$(SIZE) $@

$(BUILD) $(BUILD)/board:
	mkdir -p $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
