# Dual-core µOS++ IIIe SMP demo & verification suite linking libtlb_smmu.a.

CROSS      ?= arm-none-eabi-
CC          = $(CROSS)gcc
CXX         = $(CROSS)g++
SIZE        = $(CROSS)size

UOS_ROOT   ?= /home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii
UOS_TESTS  ?= $(UOS_ROOT)/tests
UOS_BUILD  ?= $(UOS_TESTS)/build/cortexm-pico2-pizero-cmake-gcc-debug
XP         := $(UOS_BUILD)/xpacks/@micro-os-plus

SYS_KHZ    ?= 250000
SD_SPI_MHZ ?= 25
FRAMES_KB  ?= 128

LIB_DIR    := ../..
LIB        := $(LIB_DIR)/build-$(SYS_KHZ)/libtlb_smmu.a
BUILD      ?= build-$(SYS_KHZ)

CPUFLAGS    = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16

DEFS        = -DHW_BUILD -DOS_NCPU=2 -DOS_USE_OS_APP_CONFIG_H \
              -DOS_USE_SMP_SCHEDULER=1 -D__ARM_ARCH_8M_MAIN__ -DSEMIHOST \
              -DPICO2_UART_TX_PIN=0 -DPICO2_UART_RX_PIN=1 \
              -DPICO2_PSRAM_CS_PIN=47 -DPICO2_LED_PIN=5 \
              -DPICO2_SYS_CLK_KHZ=$(SYS_KHZ) -DSD_SPI_MHZ=$(SD_SPI_MHZ) \
              -DFRAMES_KB=$(FRAMES_KB) $(EXTRA_DEFS)

INCS        = -I$(LIB_DIR)/include \
              -I$(UOS_ROOT)/include \
              -I$(UOS_ROOT)/include/cmsis-plus/legacy \
              -I$(XP)/micro-os-plus-iii-cortexm/include-rp2350 \
              -I$(XP)/micro-os-plus-iii-cortexm/include \
              -I$(UOS_TESTS)/platforms/cortexm-pico2/include \
              -I$(XP)/micro-os-plus-iii-devices-rp2xxx/soc/rp2350/include \
              -I$(XP)/micro-os-plus-iii-devices-rp2xxx/soc/rp2350/include/cmsis

COMMON      = $(CPUFLAGS) $(DEFS) $(INCS) -O2 -g3 -ffunction-sections \
              -fdata-sections -fsigned-char -Wall -Wextra
CFLAGS      = $(COMMON) -std=gnu11 -Wno-unused-parameter
CXXFLAGS    = $(COMMON) -std=gnu++20 -fno-exceptions -fno-rtti \
              -fno-use-cxa-atexit -Wno-unused-parameter
LDFLAGS     = $(CPUFLAGS) -nostartfiles -Wl,--gc-sections \
              -Wl,-Map,$(BUILD)/tlb-smp-demo.map -Tdemo.ld \
              --specs=nano.specs -Wl,--no-warn-rwx-segments

# µOS++ IIIe SMP kernel, RP2350 Cortex-M33 SMP port, and BSP
UOS_CPP = \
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
  $(XP)/micro-os-plus-iii-cortexm/src/rtos/os-core-rp2350.cpp \
  $(XP)/micro-os-plus-iii-cortexm/src/semihosting-exit.cpp \
  $(UOS_TESTS)/platforms/cortexm-pico2/glue/multicore.cpp \
  $(UOS_TESTS)/platforms/cortexm-pico2/glue/psram.cpp \
  $(UOS_TESTS)/platforms/cortexm-pico2/glue/uart.cpp \
  $(UOS_TESTS)/platforms/cortexm-pico2/src/clocks.cpp \
  $(UOS_TESTS)/platforms/cortexm-pico2/src/led.cpp

UOS_C = \
  $(UOS_ROOT)/src/libc/_sbrk.c \
  $(UOS_ROOT)/src/libc/stdlib/assert.c \
  $(UOS_ROOT)/src/libc/stdlib/exit.c \
  $(UOS_ROOT)/src/libc/stdlib/init-fini.c \
  $(UOS_ROOT)/src/libc/stdlib/timegm.c \
  $(UOS_TESTS)/board-tests/cortexm/syscalls.c \
  $(UOS_TESTS)/platforms/cortexm-pico2/src/init-fini-stubs.c \
  $(XP)/micro-os-plus-iii-devices-rp2xxx/soc/rp2350/src/system_rp2350.c

UOS_S = \
  $(UOS_TESTS)/platforms/cortexm-pico2/src/boot.S \
  $(UOS_TESTS)/platforms/cortexm-pico2/src/interrupt-vectors.S

UOS_OBJS = $(addprefix $(BUILD)/uos/,$(notdir $(UOS_CPP:.cpp=.cpp.o))) \
           $(addprefix $(BUILD)/uos/,$(notdir $(UOS_C:.c=.c.o))) \
           $(addprefix $(BUILD)/uos/,$(notdir $(UOS_S:.S=.S.o)))

ELF = $(BUILD)/tlb-smp-demo.elf

.PHONY: all clean lib
all: $(ELF)

lib:
	$(MAKE) -C $(LIB_DIR) SYS_KHZ=$(SYS_KHZ) SD_SPI_MHZ=$(SD_SPI_MHZ)

$(LIB): lib

$(BUILD)/uos:
	@mkdir -p $@

define GEN_UOS_CPP
$(BUILD)/uos/$(notdir $(1:.cpp=.cpp.o)): $(1) | $(BUILD)/uos
	$(CXX) $(CXXFLAGS) -c $$< -o $$@
endef
define GEN_UOS_C
$(BUILD)/uos/$(notdir $(1:.c=.c.o)): $(1) | $(BUILD)/uos
	$(CC) $(CFLAGS) -c $$< -o $$@
endef
define GEN_UOS_S
$(BUILD)/uos/$(notdir $(1:.S=.S.o)): $(1) | $(BUILD)/uos
	$(CC) $(COMMON) -x assembler-with-cpp -c $$< -o $$@
endef

$(foreach f,$(UOS_CPP),$(eval $(call GEN_UOS_CPP,$(f))))
$(foreach f,$(UOS_C),$(eval $(call GEN_UOS_C,$(f))))
$(foreach f,$(UOS_S),$(eval $(call GEN_UOS_S,$(f))))

$(BUILD)/main.cpp.o: main.cpp | $(BUILD)/uos
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(ELF): $(UOS_OBJS) $(BUILD)/main.cpp.o $(LIB) demo.ld
	$(CXX) $(UOS_OBJS) $(BUILD)/main.cpp.o \
	       -Wl,--whole-archive $(LIB) -Wl,--no-whole-archive \
	       $(LDFLAGS) -o $@ -lm
	$(SIZE) -A $@ | grep -E "text|data|bss|heap|stack|Total"

clean:
	rm -rf build-*
