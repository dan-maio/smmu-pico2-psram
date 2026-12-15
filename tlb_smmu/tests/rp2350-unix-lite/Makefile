# Native 250 MHz Dual-Core "Unix-Lite OS" on RP2350-PiZero:
#   µOS++ IIIe SMP + libtlb_smmu.a + FAT32 (Part 1) + 1 GB Swap (Part 2) +
#   Dynamically loaded Cortex-M33 PIC userland apps (/HELLO.BIN, /VMEM.BIN).

CROSS      ?= arm-none-eabi-
CC          = $(CROSS)gcc
CXX         = $(CROSS)g++
OBJCOPY     = $(CROSS)objcopy
SIZE        = $(CROSS)size

RV_TOOLCHAIN ?= /home/dan/.local/xPacks/@xpack-dev-tools/riscv-none-elf-gcc/15.2.0-1.1/.content/bin
RV_CC         = $(RV_TOOLCHAIN)/riscv-none-elf-gcc
RV_OBJCOPY    = $(RV_TOOLCHAIN)/riscv-none-elf-objcopy

UOS_ROOT   ?= /home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii
UOS_TESTS  ?= $(UOS_ROOT)/tests
UOS_BUILD  ?= $(UOS_TESTS)/build/cortexm-pico2-pizero-cmake-gcc-debug
XP         := $(UOS_BUILD)/xpacks/@micro-os-plus

SYS_KHZ    ?= 250000
SD_SPI_MHZ ?= 25
SD_PIO_SDIO?= 0
FRAMES_KB  ?= 128
INTERACTIVE?= 0

SD_TAG     := $(if $(filter 1,$(SD_PIO_SDIO)),sdio,spi)$(SD_SPI_MHZ)
LIB_BUILD  := $(if $(filter spi25,$(SD_TAG)),build-$(SYS_KHZ),build-$(SYS_KHZ)-$(SD_TAG))
LIB_DIR    := ../..
LIB        := $(LIB_DIR)/$(LIB_BUILD)/libtlb_smmu.a
BUILD      ?= build-$(SYS_KHZ)

CPUFLAGS    = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16

DEFS        = -DHW_BUILD -DOS_NCPU=2 -DOS_USE_OS_APP_CONFIG_H \
              -DOS_USE_SMP_SCHEDULER=1 -D__ARM_ARCH_8M_MAIN__ -DSEMIHOST \
              -DPICO2_UART_TX_PIN=0 -DPICO2_UART_RX_PIN=1 \
              -DPICO2_PSRAM_CS_PIN=47 -DPICO2_LED_PIN=5 \
              -DPICO2_SYS_CLK_KHZ=$(SYS_KHZ) -DSD_SPI_MHZ=$(SD_SPI_MHZ) \
              -DSD_PIO_SDIO=$(SD_PIO_SDIO) \
              -DFRAMES_KB=$(FRAMES_KB) -DINTERACTIVE_SHELL=$(INTERACTIVE) \
              $(EXTRA_DEFS)

INCS        = -I$(BUILD) -I. -I$(LIB_DIR)/include \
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
              -Wl,-Map,$(BUILD)/rp2350-unix-lite.map -Tunix.ld \
              --specs=nano.specs -Wl,--no-warn-rwx-segments

# Standalone PIC userland app compiler flags (zero libc, pure Thumb-2 PIC!)
APP_CFLAGS    = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
                -fPIC -Os -ffreestanding -nostdlib -Wall -Wextra -std=gnu11
APP_LDFLAGS   = -Tapps/app.ld -nostdlib -Wl,--build-id=none

# Hazard3 RISC-V (RV32IMAC + Zba/Zbb/Zbs) supervisor & PIC userland flags!
RV_ARCH       = -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32
RV_SUP_CFLAGS = $(RV_ARCH) -Os -ffreestanding -nostdlib -Wall -Wextra
RV_APP_CFLAGS = $(RV_ARCH) -fPIC -Os -ffreestanding -nostdlib -Wall -Wextra -std=gnu11
RV_APP_LDFLAGS= -Tapps_rv/app_rv.ld -nostdlib -Wl,--build-id=none -Wl,--no-warn-rwx-segments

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

ELF = $(BUILD)/rp2350-unix-lite.elf

.PHONY: all clean lib elf
all: lib
	$(MAKE) elf

elf: $(ELF)

lib:
	$(MAKE) -C $(LIB_DIR) BUILD=$(LIB_BUILD) SYS_KHZ=$(SYS_KHZ) SD_SPI_MHZ=$(SD_SPI_MHZ) SD_PIO_SDIO=$(SD_PIO_SDIO)

$(BUILD)/uos $(BUILD)/apps $(BUILD)/apps_rv:
	@mkdir -p $@

# Build standalone Cortex-M33 PIC userland apps
$(BUILD)/apps/%.elf: apps/%.c unix_abi.h apps/app.ld | $(BUILD)/apps
	$(CC) $(APP_CFLAGS) $< $(APP_LDFLAGS) -o $@

$(BUILD)/apps/%.bin: $(BUILD)/apps/%.elf
	$(OBJCOPY) -O binary $< $@
	@ls -l $@

# The two 1000x1000 float solver apps (sources in ../rp2350-unix-mixt/solver).
SOLVER_DIR    = ../rp2350-unix-mixt/solver
$(BUILD)/apps/mat_arm.elf: $(SOLVER_DIR)/mat_arm.c $(SOLVER_DIR)/mat_common.h unix_abi.h apps/app.ld | $(BUILD)/apps
	$(CC) $(APP_CFLAGS) $< $(APP_LDFLAGS) -o $@

# Hazard3 has no FPU: link the libgcc soft-float routines into the app.
$(BUILD)/apps_rv/mat_rv.elf: $(SOLVER_DIR)/mat_rv.c $(SOLVER_DIR)/mat_common.h unix_abi.h rv_sup/rv_bridge.h apps_rv/app_rv.ld | $(BUILD)/apps_rv
	$(RV_CC) $(RV_APP_CFLAGS) $< $(RV_APP_LDFLAGS) -lgcc -o $@

# Build Hazard3 RISC-V Core 1 supervisor + RV32IMAC PIC userland apps!
$(BUILD)/apps_rv/rv_sup.elf: rv_sup/rv_entry.S rv_sup/rv_sup.c rv_sup/rv_bridge.h unix_abi.h rv_sup/rv_sup.ld | $(BUILD)/apps_rv
	$(RV_CC) $(RV_SUP_CFLAGS) -Trv_sup/rv_sup.ld -Wl,--no-warn-rwx-segments rv_sup/rv_entry.S rv_sup/rv_sup.c -o $@ -lgcc

$(BUILD)/apps_rv/rv_sup.bin: $(BUILD)/apps_rv/rv_sup.elf
	$(RV_OBJCOPY) -O binary $< $@
	@ls -l $@

$(BUILD)/apps_rv/%.elf: apps_rv/%.c unix_abi.h rv_sup/rv_bridge.h apps_rv/app_rv.ld | $(BUILD)/apps_rv
	$(RV_CC) $(RV_APP_CFLAGS) $< $(RV_APP_LDFLAGS) -o $@

$(BUILD)/apps_rv/%.bin: $(BUILD)/apps_rv/%.elf
	$(RV_OBJCOPY) -O binary $< $@
	@ls -l $@

$(BUILD)/seed_apps.h: $(BUILD)/apps/hello.bin $(BUILD)/apps/vmem.bin $(BUILD)/apps/smpapp.bin $(BUILD)/apps/prod.bin $(BUILD)/apps/cons.bin $(BUILD)/apps/quiet.bin $(BUILD)/apps/case.bin $(BUILD)/apps_rv/rv_sup.bin $(BUILD)/apps_rv/hello_rv.bin $(BUILD)/apps_rv/cons_rv.bin $(BUILD)/apps_rv/prod_rv.bin $(BUILD)/apps_rv/case_rv.bin $(BUILD)/apps_rv/vmem_rv.bin $(BUILD)/apps_rv/smpapp_rv.bin $(BUILD)/apps_rv/quiet_rv.bin $(BUILD)/apps/mat_arm.bin $(BUILD)/apps_rv/mat_rv.bin
	@python3 -c "import pathlib; out=['#pragma once','#include <stdint.h>']; [out.append(f'static const uint8_t g_seed_{n}_bin[{len(d)}] = {{ ' + ', '.join(f'0x{b:02x}' for b in d) + ' };') for n,p in [('hello','$(BUILD)/apps/hello.bin'),('vmem','$(BUILD)/apps/vmem.bin'),('smpapp','$(BUILD)/apps/smpapp.bin'),('prod','$(BUILD)/apps/prod.bin'),('cons','$(BUILD)/apps/cons.bin'),('quiet','$(BUILD)/apps/quiet.bin'),('case','$(BUILD)/apps/case.bin'),('rv_sup','$(BUILD)/apps_rv/rv_sup.bin'),('hello_rv','$(BUILD)/apps_rv/hello_rv.bin'),('cons_rv','$(BUILD)/apps_rv/cons_rv.bin'),('prod_rv','$(BUILD)/apps_rv/prod_rv.bin'),('case_rv','$(BUILD)/apps_rv/case_rv.bin'),('vmem_rv','$(BUILD)/apps_rv/vmem_rv.bin'),('smpapp_rv','$(BUILD)/apps_rv/smpapp_rv.bin'),('quiet_rv','$(BUILD)/apps_rv/quiet_rv.bin'),('mat_arm','$(BUILD)/apps/mat_arm.bin'),('mat_rv','$(BUILD)/apps_rv/mat_rv.bin')] for d in [pathlib.Path(p).read_bytes()]]; pathlib.Path('$@').write_text('\n'.join(out)+'\n')"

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

$(BUILD)/fat32.cpp.o: fat32.cpp fat32.h | $(BUILD)/uos
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/main.cpp.o: main.cpp fat32.h unix_abi.h rv_sup/rv_bridge.h $(BUILD)/seed_apps.h | $(BUILD)/uos
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(ELF): $(UOS_OBJS) $(BUILD)/fat32.cpp.o $(BUILD)/main.cpp.o $(LIB) unix.ld
	$(CXX) $(UOS_OBJS) $(BUILD)/fat32.cpp.o $(BUILD)/main.cpp.o \
	       -Wl,--whole-archive $(LIB) -Wl,--no-whole-archive \
	       $(LDFLAGS) -o $@ -lm
	$(SIZE) -A $@ | grep -E "text|data|bss|heap|stack|Total"

# Convenience target: `make app-calc` builds external PIC app `CALC.BIN`
# ready for `./shell.sh --push CALC.BIN`!
app-%: $(BUILD)/apps/%.bin
	@cp $< $(shell echo $* | tr 'a-z' 'A-Z').BIN
	@echo "Built external PIC app: $(shell echo $* | tr 'a-z' 'A-Z').BIN"

clean:
	rm -rf build-*
