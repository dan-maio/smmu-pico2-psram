# Dual-Core µOS++ IIIe SMP + smmu Blocked 1500 x 1500 double Linear Solver
# on the Waveshare RP2350-PiZero (2x Cortex-M33 SMP, 1 GB microSD swap).
#
#   make                         build N=1500, B=50 @ 250 MHz (2 cores)
#   make SYS_KHZ=150000          build N=1500, B=50 @ 150 MHz (2 cores)
#   make MAT_N=300               quick 300x300 2-core sanity build
#   ./run.sh [elf]               flash via OpenOCD and run

UOS_ROOT  ?= /home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii
UOS_TESTS ?= $(UOS_ROOT)/tests
UOS_BUILD ?= $(UOS_TESTS)/build/cortexm-pico2-pizero-cmake-gcc-debug
PICO2     := $(UOS_TESTS)/platforms/cortexm-pico2
CORTEXM   := $(UOS_BUILD)/xpacks/@micro-os-plus/micro-os-plus-iii-cortexm
DEVICE    := $(UOS_BUILD)/xpacks/@micro-os-plus/micro-os-plus-iii-devices-rp2xxx/soc/rp2350

ROOT   := ../..
SMMU   := $(ROOT)/smmu
SDSWAP := ../rp2350-pizero-sdswap

CROSS ?= arm-none-eabi-
CC    := $(CROSS)gcc
CXX   := $(CROSS)g++
SIZE  := $(CROSS)size

SYS_KHZ    ?= 250000
MAT_N      ?= 1500
MAT_B      ?= 50
MAT_FLOAT  ?= 0
ifeq ($(MAT_FLOAT),1)
FRAMES_KB  ?= 208
PREC_TAG   := f32
PREC_DEF   := -DMAT_FLOAT=1
else
FRAMES_KB  ?= 128
PREC_TAG   := f64
PREC_DEF   :=
endif
SD_SPI_MHZ ?= 25
BUILD      := build-$(PREC_TAG)-n$(MAT_N)-$(SYS_KHZ)
ELF        := $(BUILD)/smmu-smp-sdmat.elf

ARCH := -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
DEFS := -DHW_BUILD -DOS_NCPU=2 -DOS_USE_OS_APP_CONFIG_H -DOS_USE_SMP_SCHEDULER=1 \
        -D__ARM_ARCH_8M_MAIN__ -DSEMIHOST \
        -DPICO2_UART_TX_PIN=0 -DPICO2_UART_RX_PIN=1 -DPICO2_PSRAM_CS_PIN=47 \
        -DPICO2_LED_PIN=5 -DPICO2_SYS_CLK_KHZ=$(SYS_KHZ) \
        -DMAT_N=$(MAT_N) -DMAT_B=$(MAT_B) -DFRAMES_KB=$(FRAMES_KB) \
        -DSD_SPI_MHZ=$(SD_SPI_MHZ) $(PREC_DEF) $(EXTRA_DEFS)
INCS := -I$(UOS_ROOT)/include -I$(UOS_ROOT)/include/cmsis-plus/legacy \
        -I$(CORTEXM)/include-rp2350 -I$(CORTEXM)/include \
        -I$(PICO2)/include -I$(DEVICE)/include -I$(DEVICE)/include/cmsis \
        -I$(SMMU)/include -I$(SDSWAP) -I.
OPT  := $(ARCH) $(DEFS) $(INCS) -O2 -g3 -ffunction-sections -fdata-sections \
        -fsigned-char -Wall -Wextra
CXXFLAGS := $(OPT) -std=c++20 -fabi-version=0 -fno-exceptions -fno-rtti \
            -fno-use-cxa-atexit -Wno-unused-parameter
CFLAGS   := $(OPT) -std=gnu11 -Wno-unused-parameter
ASFLAGS  := $(OPT) -x assembler-with-cpp
LDFLAGS  := $(ARCH) -nostartfiles -Wl,--gc-sections -Wl,-Map,$(BUILD)/smmu-smp-sdmat.map \
            -Tsmp-sdmat.ld --specs=nano.specs -Wl,--no-warn-rwx-segments

# µOS++ IIIe SMP kernel, C/C++ runtime, Cortex-M33 RP2350 SMP port & board BSP.
UOS_CPP := \
  $(UOS_ROOT)/src/diag/trace.cpp \
  $(UOS_ROOT)/src/libc/stdlib/atexit.cpp \
  $(UOS_ROOT)/src/libc/stdlib/malloc.cpp \
  $(UOS_ROOT)/src/libcpp/chrono.cpp \
  $(UOS_ROOT)/src/libcpp/condition-variable.cpp \
  $(UOS_ROOT)/src/libcpp/cxx.cpp \
  $(UOS_ROOT)/src/libcpp/memory-resource.cpp \
  $(UOS_ROOT)/src/libcpp/mutex.cpp \
  $(UOS_ROOT)/src/libcpp/new.cpp \
  $(UOS_ROOT)/src/libcpp/system-error.cpp \
  $(UOS_ROOT)/src/libcpp/thread.cpp \
  $(UOS_ROOT)/src/memory/block-pool.cpp \
  $(UOS_ROOT)/src/memory/first-fit-top.cpp \
  $(UOS_ROOT)/src/memory/lifo.cpp \
  $(UOS_ROOT)/src/rtos/internal/os-flags.cpp \
  $(UOS_ROOT)/src/rtos/internal/os-lists.cpp \
  $(UOS_ROOT)/src/rtos/os-c-wrapper.cpp \
  $(UOS_ROOT)/src/rtos/os-clocks.cpp \
  $(UOS_ROOT)/src/rtos/os-condvar.cpp \
  $(UOS_ROOT)/src/rtos/os-core.cpp \
  $(UOS_ROOT)/src/rtos/os-evflags.cpp \
  $(UOS_ROOT)/src/rtos/os-idle.cpp \
  $(UOS_ROOT)/src/rtos/os-main.cpp \
  $(UOS_ROOT)/src/rtos/os-memory.cpp \
  $(UOS_ROOT)/src/rtos/os-mempool.cpp \
  $(UOS_ROOT)/src/rtos/os-mqueue.cpp \
  $(UOS_ROOT)/src/rtos/os-mutex.cpp \
  $(UOS_ROOT)/src/rtos/os-semaphore.cpp \
  $(UOS_ROOT)/src/rtos/os-thread.cpp \
  $(UOS_ROOT)/src/rtos/os-timer.cpp \
  $(UOS_ROOT)/src/startup/initialise-free-store.cpp \
  $(UOS_ROOT)/src/utils/lists.cpp \
  $(CORTEXM)/src/rtos/os-core-rp2350.cpp \
  $(CORTEXM)/src/semihosting-exit.cpp \
  $(PICO2)/glue/multicore.cpp \
  $(PICO2)/glue/psram.cpp \
  $(PICO2)/glue/uart.cpp \
  $(PICO2)/src/clocks.cpp \
  $(PICO2)/src/led.cpp

UOS_C := \
  $(UOS_ROOT)/src/libc/_sbrk.c \
  $(UOS_ROOT)/src/libc/stdlib/assert.c \
  $(UOS_ROOT)/src/libc/stdlib/exit.c \
  $(UOS_ROOT)/src/libc/stdlib/init-fini.c \
  $(UOS_ROOT)/src/libc/stdlib/timegm.c \
  $(UOS_TESTS)/board-tests/cortexm/syscalls.c \
  $(PICO2)/src/init-fini-stubs.c \
  $(DEVICE)/src/system_rp2350.c

UOS_S := \
  $(PICO2)/src/boot.S \
  $(PICO2)/src/interrupt-vectors.S

SMMU_C := smmu-core.c smmu-emulate.c smmu-mpu.c smmu-backend-memory.c
SMMU_S := smmu-fault-m33.S
APP_CPP := main.cpp rtos-smmu-glue.cpp sdcard.cpp

OBJS := \
  $(addprefix $(BUILD)/uos/,$(addsuffix .o,$(notdir $(UOS_CPP) $(UOS_C) $(UOS_S)))) \
  $(addprefix $(BUILD)/,$(addsuffix .o,$(SMMU_C) $(SMMU_S) $(APP_CPP)))

vpath %.cpp $(dir $(UOS_CPP)) $(SDSWAP) .
vpath %.c   $(dir $(UOS_C)) $(SMMU)/src .
vpath %.S   $(dir $(UOS_S)) $(SMMU)/src

HDRS := $(wildcard $(SMMU)/include/smmu/*.h) $(SMMU)/src/smmu-internal.h \
        $(SDSWAP)/sdcard.h

all: $(ELF)

$(BUILD)/uos/%.cpp.o: %.cpp | $(BUILD)/uos
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/uos/%.c.o: %.c | $(BUILD)/uos
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/uos/%.S.o: %.S | $(BUILD)/uos
	$(CC) $(ASFLAGS) -c $< -o $@

$(BUILD)/%.cpp.o: %.cpp $(HDRS) | $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@
$(BUILD)/%.c.o: %.c $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@
$(BUILD)/%.S.o: %.S | $(BUILD)
	$(CC) $(ASFLAGS) -c $< -o $@

$(ELF): $(OBJS) smp-sdmat.ld
	$(CXX) $(OBJS) $(LDFLAGS) -o $@ -lm
	$(SIZE) -A $@ | grep -E "text|data|bss|heap|stack|Total"

$(BUILD) $(BUILD)/uos:
	mkdir -p $@

clean:
	rm -rf build-*

.PHONY: all clean
