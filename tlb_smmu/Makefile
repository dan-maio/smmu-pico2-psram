# Builds libtlb_smmu.a (standalone Cortex-M33 Software MMU + 32-entry ASID
# Software TLB + 2-level page tables + Linux mmap/vmalloc + RP2350 µOS++ SMP).

CROSS     ?= arm-none-eabi-
CC         = $(CROSS)gcc
CXX        = $(CROSS)g++
AR         = $(CROSS)ar

UOS_ROOT  ?= /home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii
UOS_TESTS ?= $(UOS_ROOT)/tests
UOS_BUILD ?= $(UOS_TESTS)/build/cortexm-pico2-pizero-cmake-gcc-debug
XP        := $(UOS_BUILD)/xpacks/@micro-os-plus

SYS_KHZ   ?= 250000
SD_SPI_MHZ?= 42
SD_PIO_SDIO ?= 1
BUILD     ?= build-$(SYS_KHZ)

CPUFLAGS   = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16

DEFS       = -DHW_BUILD -DOS_NCPU=2 -DOS_USE_OS_APP_CONFIG_H \
             -DOS_USE_SMP_SCHEDULER=1 -D__ARM_ARCH_8M_MAIN__ -DSEMIHOST \
             -DPICO2_UART_TX_PIN=0 -DPICO2_UART_RX_PIN=1 \
             -DPICO2_PSRAM_CS_PIN=47 -DPICO2_LED_PIN=5 \
             -DPICO2_SYS_CLK_KHZ=$(SYS_KHZ) -DSD_SPI_MHZ=$(SD_SPI_MHZ) \
             -DSD_PIO_SDIO=$(SD_PIO_SDIO) $(EXTRA_DEFS)

INCS       = -Iinclude \
             -I$(UOS_ROOT)/include \
             -I$(UOS_ROOT)/include/cmsis-plus/legacy \
             -I$(XP)/micro-os-plus-iii-cortexm/include-rp2350 \
             -I$(XP)/micro-os-plus-iii-cortexm/include \
             -I$(UOS_TESTS)/platforms/cortexm-pico2/include \
             -I$(XP)/micro-os-plus-iii-devices-rp2xxx/soc/rp2350/include \
             -I$(XP)/micro-os-plus-iii-devices-rp2xxx/soc/rp2350/include/cmsis

COMMON     = $(CPUFLAGS) $(DEFS) $(INCS) -O2 -g3 -ffunction-sections \
             -fdata-sections -fsigned-char -Wall -Wextra
CFLAGS     = $(COMMON) -std=gnu11 -Wno-unused-parameter
CXXFLAGS   = $(COMMON) -std=gnu++20 -fno-exceptions -fno-rtti \
             -fno-use-cxa-atexit -Wno-unused-parameter

CORE_C     = src/tlb_core.c src/tlb_vma.c src/tlb_shm.c src/tlb_emulate.c \
             src/tlb_mpu.c src/backends/backend_memory.c \
             src/backends/backend_tiered.c
CORE_S     = src/tlb_fault_m33.S
SD_BACKEND_CPP = $(if $(filter 1,$(SD_PIO_SDIO)),src/backends/backend_sdio_pio.cpp,src/backends/backend_sdcard.cpp)
PORT_CPP   = $(SD_BACKEND_CPP) src/ports/rp2350_uos_smp.cpp

OBJS       = $(patsubst src/%.c,$(BUILD)/%.c.o,$(CORE_C)) \
             $(patsubst src/%.S,$(BUILD)/%.S.o,$(CORE_S)) \
             $(patsubst src/%.cpp,$(BUILD)/%.cpp.o,$(PORT_CPP))

LIB        = $(BUILD)/libtlb_smmu.a

.PHONY: all clean
all: $(LIB)

HDRS       = $(wildcard include/tlb_smmu/*.h src/*.h)

$(BUILD)/%.c.o: src/%.c $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.S.o: src/%.S $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(COMMON) -x assembler-with-cpp -c $< -o $@

$(BUILD)/%.cpp.o: src/%.cpp $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB): $(OBJS)
	$(AR) rcs $@ $^
	@echo "Built $@"

clean:
	rm -rf build-*
