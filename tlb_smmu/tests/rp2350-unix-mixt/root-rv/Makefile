# Makefile - RISC-V root of RP2350-UnixMixt: the same OS as the ARM root
#            (../../rp2350-unix-lite/main.cpp), built for 2x Hazard3 µOS++ SMP
#            (micro-os-plus-iii-riscv); ARM apps run on Core 1 switched to
#            Cortex-M33 (arm_sup guest supervisor).

ARM_TOOLCHAIN ?= /home/dan/.local/xPacks/@xpack-dev-tools/arm-none-eabi-gcc/15.2.1-1.1.1/.content/bin
ARM_CC         = $(ARM_TOOLCHAIN)/arm-none-eabi-gcc
ARM_OBJCOPY    = $(ARM_TOOLCHAIN)/arm-none-eabi-objcopy

RV_TOOLCHAIN  ?= /home/dan/.local/xPacks/@xpack-dev-tools/riscv-none-elf-gcc/15.2.0-1.1/.content/bin
RV_CC          = $(RV_TOOLCHAIN)/riscv-none-elf-gcc
RV_CXX         = $(RV_TOOLCHAIN)/riscv-none-elf-g++
RV_OBJCOPY     = $(RV_TOOLCHAIN)/riscv-none-elf-objcopy
RV_SIZE        = $(RV_TOOLCHAIN)/riscv-none-elf-size

UOS_ROOT      ?= /home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii
UOS_RV_ROOT   ?= /home/dan/Desktop/micro-os-plu-iii-smp-riscv-pr-github/micro-os-plus-iii-riscv

SYS_KHZ       ?= 250000
SD_SPI_MHZ    ?= 42
SD_PIO_SDIO   ?= 0
FRAMES_KB     ?= 128
INTERACTIVE   ?= 0

SD_TAG        := $(if $(filter 1,$(SD_PIO_SDIO)),sdio,spi)$(SD_SPI_MHZ)
LIB_BUILD     := $(if $(filter spi25,$(SD_TAG)),build-rv-$(SYS_KHZ),build-rv-$(SYS_KHZ)-$(SD_TAG))
LIB_DIR       := ../../..
LITE_DIR      := ../../rp2350-unix-lite
LIB           := $(LIB_DIR)/$(LIB_BUILD)/libtlb_smmu_rv.a
BUILD         ?= build-rv-$(SYS_KHZ)

RV_FLAGS       = -march=rv32ima_zicsr_zifencei_zba_zbb_zbs_zbkb_zca_zcb_zcmp \
                 -mabi=ilp32 -mcmodel=medany
RV_LINK_FLAGS  = -march=rv32imc_zicsr_zifencei -mabi=ilp32

DEFS           = -DHW_BUILD -DTRACE -DOS_NCPU=2 -DOS_USE_OS_APP_CONFIG_H \
                 -DOS_USE_SMP_SCHEDULER=1 -D__ARM_EABI__ -DSEMIHOST_TRAP_CHOSEN \
                 -DPICO2_PSRAM_COPY -DPICO2_PSRAM_CS_PIN=47 \
                 -DPICO2_UART_TX_PIN=0 -DPICO2_UART_RX_PIN=1 -DPICO2_LED_PIN=5 \
                 -DPORT_GREETING=\"RP2350-UnixMixt-RV32-Root\" \
                 -DPICO2_SYS_CLK_KHZ=$(SYS_KHZ) -DSD_SPI_MHZ=$(SD_SPI_MHZ) \
                 -DSD_PIO_SDIO=$(SD_PIO_SDIO) \
                 -DFRAMES_KB=$(FRAMES_KB) -DINTERACTIVE_SHELL=$(INTERACTIVE) \
                 $(EXTRA_DEFS)

INCS           = -I$(BUILD) -I. -I.. -I../shared -I$(LITE_DIR) -I$(LIB_DIR)/include \
                 -I$(UOS_RV_ROOT)/test/pico2-rp2350b-psram/include \
                 -I$(UOS_RV_ROOT)/test/boards/pico2/include \
                 -I$(UOS_RV_ROOT)/include \
                 -I$(UOS_ROOT)/include \
                 -I$(UOS_ROOT)/include/cmsis-plus/legacy

COMMON         = $(RV_FLAGS) $(DEFS) $(INCS) -O2 -g3 \
                 -ffunction-sections -fdata-sections -Wall -Wextra
CFLAGS         = $(COMMON) -include $(UOS_RV_ROOT)/include/riscv-eabi-compat.h \
                 -std=gnu11 -Wno-unused-parameter
CXXFLAGS       = $(COMMON) -include $(UOS_RV_ROOT)/include/riscv-eabi-compat.h \
                 -std=gnu++20 -fno-exceptions -fno-rtti -fno-use-cxa-atexit \
                 -Wno-unused-parameter
LDFLAGS        = $(RV_FLAGS) $(RV_LINK_FLAGS) -nostartfiles -Wl,--gc-sections \
                 -Wl,-Map,$(BUILD)/rp2350-unix-mixt-rv.map -Tunix_rv.ld \
                 --specs=nano.specs -Wl,--no-warn-rwx-segments

# ARM Cortex-M33 guest supervisor + ARM PIC userland app flags
ARM_SUP_CFLAGS = -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 \
                 -Os -ffreestanding -nostdlib -Wall -Wextra
ARM_APP_CFLAGS = $(ARM_SUP_CFLAGS) -fPIC -std=gnu11
ARM_APP_LDFLAGS= -T$(LITE_DIR)/apps/app.ld -nostdlib -Wl,--build-id=none

# Hazard3 RISC-V PIC userland app flags
RV_APP_CFLAGS  = -march=rv32imac_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 \
                 -fPIC -Os -ffreestanding -nostdlib -Wall -Wextra -std=gnu11
RV_APP_LDFLAGS = -T$(LITE_DIR)/apps_rv/app_rv.ld -nostdlib -Wl,--build-id=none \
                 -Wl,--no-warn-rwx-segments

# Core µOS++ IIIe kernel + RISC-V port + RP2350B board sources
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
  $(UOS_RV_ROOT)/src/trap.cpp \
  $(UOS_RV_ROOT)/src/startup.cpp \
  $(UOS_RV_ROOT)/src/trace.cpp \
  $(UOS_RV_ROOT)/src/syscalls-time.cpp \
  $(UOS_RV_ROOT)/src/mmu.cpp \
  $(UOS_RV_ROOT)/src/soft-irq.cpp \
  $(UOS_RV_ROOT)/src/semihosting-exit.cpp \
  $(UOS_RV_ROOT)/src/rtos/os-core.cpp \
  $(UOS_RV_ROOT)/test/boards/pico2/src/board.cpp \
  $(UOS_RV_ROOT)/test/boards/pico2/src/clocks.cpp \
  $(UOS_RV_ROOT)/test/boards/pico2/src/led.cpp \
  $(UOS_RV_ROOT)/test/boards/pico2/src/multicore.cpp \
  $(UOS_RV_ROOT)/test/boards/pico2/src/psram.cpp \
  $(UOS_RV_ROOT)/test/boards/pico2/src/uart.cpp

UOS_C = \
  $(UOS_ROOT)/src/libc/_sbrk.c \
  $(UOS_ROOT)/src/libc/stdlib/assert.c \
  $(UOS_ROOT)/src/libc/stdlib/exit.c \
  $(UOS_ROOT)/src/libc/stdlib/init-fini.c \
  $(UOS_ROOT)/src/libc/stdlib/timegm.c \
  $(UOS_RV_ROOT)/src/syscalls.c

UOS_S = \
  $(UOS_RV_ROOT)/src/startup.S \
  $(UOS_RV_ROOT)/src/trap.S \
  $(UOS_RV_ROOT)/test/boards/pico2/src/image-def.S \
  $(UOS_RV_ROOT)/test/boards/pico2/src/secondary.S

# Disambiguate trace.cpp (kernel diag/trace.cpp vs riscv src/trace.cpp) and os-core.cpp!
UOS_OBJS = $(patsubst $(UOS_ROOT)/%.cpp,$(BUILD)/uos/k_%.cpp.o,$(filter $(UOS_ROOT)/%,$(UOS_CPP))) \
           $(patsubst $(UOS_RV_ROOT)/%.cpp,$(BUILD)/uos/rv_%.cpp.o,$(filter $(UOS_RV_ROOT)/%,$(UOS_CPP))) \
           $(patsubst $(UOS_ROOT)/%.c,$(BUILD)/uos/k_%.c.o,$(filter $(UOS_ROOT)/%,$(UOS_C))) \
           $(patsubst $(UOS_RV_ROOT)/%.c,$(BUILD)/uos/rv_%.c.o,$(filter $(UOS_RV_ROOT)/%,$(UOS_C))) \
           $(patsubst $(UOS_RV_ROOT)/%.S,$(BUILD)/uos/rv_%.S.o,$(UOS_S))

ELF = $(BUILD)/rp2350-unix-mixt-rv.elf

.PHONY: all clean lib elf
# Build libtlb_smmu_rv.a first (its own make knows its sources), then link
# against its real timestamp: a phony prerequisite never forced the relink.
all: lib
	$(MAKE) elf

elf: $(ELF)

lib:
	$(MAKE) -C $(LIB_DIR) -f Makefile.rv BUILD=$(LIB_BUILD) SYS_KHZ=$(SYS_KHZ) SD_SPI_MHZ=$(SD_SPI_MHZ) SD_PIO_SDIO=$(SD_PIO_SDIO)

$(BUILD)/apps $(BUILD)/apps_rv:
	@mkdir -p $@

# Build ARM Cortex-M33 Core 1 Guest Supervisor (3.9 KB @ 0x2007C000)!
$(BUILD)/apps/arm_sup.elf: ../arm_sup/arm_entry.S ../arm_sup/arm_sup.c ../shared/guest_bridge.h $(LITE_DIR)/unix_abi.h ../arm_sup/arm_sup.ld | $(BUILD)/apps
	$(ARM_CC) $(ARM_SUP_CFLAGS) -T../arm_sup/arm_sup.ld -Wl,--no-warn-rwx-segments ../arm_sup/arm_entry.S ../arm_sup/arm_sup.c -o $@ -lgcc

$(BUILD)/apps/arm_sup.bin: $(BUILD)/apps/arm_sup.elf
	$(ARM_OBJCOPY) -O binary $< $@
	@ls -l $@

# Build ARM Cortex-M33 PIC userland apps (shared from rp2350-unix-lite/apps/)
$(BUILD)/apps/%.elf: $(LITE_DIR)/apps/%.c $(LITE_DIR)/unix_abi.h $(LITE_DIR)/apps/app.ld | $(BUILD)/apps
	$(ARM_CC) $(ARM_APP_CFLAGS) $< $(ARM_APP_LDFLAGS) -o $@

$(BUILD)/apps/%.bin: $(BUILD)/apps/%.elf
	$(ARM_OBJCOPY) -O binary $< $@

# The two 1000x1000 float solver apps (sources in ../solver).
SOLVER_DIR     = ../solver
$(BUILD)/apps/mat_arm.elf: $(SOLVER_DIR)/mat_arm.c $(SOLVER_DIR)/mat_common.h $(LITE_DIR)/unix_abi.h $(LITE_DIR)/apps/app.ld | $(BUILD)/apps
	$(ARM_CC) $(ARM_APP_CFLAGS) $< $(ARM_APP_LDFLAGS) -o $@

# Hazard3 has no FPU: link the libgcc soft-float routines into the app.
$(BUILD)/apps_rv/mat_rv.elf: $(SOLVER_DIR)/mat_rv.c $(SOLVER_DIR)/mat_common.h $(LITE_DIR)/unix_abi.h $(LITE_DIR)/rv_sup/rv_bridge.h $(LITE_DIR)/apps_rv/app_rv.ld | $(BUILD)/apps_rv
	$(RV_CC) $(RV_APP_CFLAGS) $< $(RV_APP_LDFLAGS) -lgcc -o $@

# Build Hazard3 RISC-V PIC userland apps (shared from rp2350-unix-lite/apps_rv/)
$(BUILD)/apps_rv/%.elf: $(LITE_DIR)/apps_rv/%.c $(LITE_DIR)/unix_abi.h $(LITE_DIR)/rv_sup/rv_bridge.h $(LITE_DIR)/apps_rv/app_rv.ld | $(BUILD)/apps_rv
	$(RV_CC) $(RV_APP_CFLAGS) $< $(RV_APP_LDFLAGS) -o $@

$(BUILD)/apps_rv/%.bin: $(BUILD)/apps_rv/%.elf
	$(RV_OBJCOPY) -O binary $< $@

$(BUILD)/seed_apps_rv.h: $(BUILD)/apps/arm_sup.bin $(BUILD)/apps/hello.bin $(BUILD)/apps/vmem.bin $(BUILD)/apps/smpapp.bin $(BUILD)/apps/prod.bin $(BUILD)/apps/cons.bin $(BUILD)/apps/quiet.bin $(BUILD)/apps/case.bin $(BUILD)/apps_rv/hello_rv.bin $(BUILD)/apps_rv/cons_rv.bin $(BUILD)/apps_rv/prod_rv.bin $(BUILD)/apps_rv/case_rv.bin $(BUILD)/apps_rv/vmem_rv.bin $(BUILD)/apps_rv/smpapp_rv.bin $(BUILD)/apps_rv/quiet_rv.bin $(BUILD)/apps/mat_arm.bin $(BUILD)/apps_rv/mat_rv.bin
	@python3 -c "import pathlib; out=['#pragma once','#include <stdint.h>']; [out.append(f'static const uint8_t g_seed_{n}_bin[{len(d)}] = {{ ' + ', '.join(f'0x{b:02x}' for b in d) + ' };') for n,p in [('arm_sup','$(BUILD)/apps/arm_sup.bin'),('hello','$(BUILD)/apps/hello.bin'),('vmem','$(BUILD)/apps/vmem.bin'),('smpapp','$(BUILD)/apps/smpapp.bin'),('prod','$(BUILD)/apps/prod.bin'),('cons','$(BUILD)/apps/cons.bin'),('quiet','$(BUILD)/apps/quiet.bin'),('case','$(BUILD)/apps/case.bin'),('hello_rv','$(BUILD)/apps_rv/hello_rv.bin'),('cons_rv','$(BUILD)/apps_rv/cons_rv.bin'),('prod_rv','$(BUILD)/apps_rv/prod_rv.bin'),('case_rv','$(BUILD)/apps_rv/case_rv.bin'),('vmem_rv','$(BUILD)/apps_rv/vmem_rv.bin'),('smpapp_rv','$(BUILD)/apps_rv/smpapp_rv.bin'),('quiet_rv','$(BUILD)/apps_rv/quiet_rv.bin'),('mat_arm','$(BUILD)/apps/mat_arm.bin'),('mat_rv','$(BUILD)/apps_rv/mat_rv.bin')] for d in [pathlib.Path(p).read_bytes()]]; pathlib.Path('$@').write_text('\n'.join(out)+'\n')"

$(BUILD)/uos/k_src/diag/trace.cpp.o: $(UOS_ROOT)/src/diag/trace.cpp
	@mkdir -p $(dir $@)
	$(RV_CXX) $(CXXFLAGS) -U__ARM_EABI__ -c $< -o $@

$(BUILD)/uos/k_%.cpp.o: $(UOS_ROOT)/%.cpp
	@mkdir -p $(dir $@)
	$(RV_CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/uos/rv_%.cpp.o: $(UOS_RV_ROOT)/%.cpp
	@mkdir -p $(dir $@)
	$(RV_CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/uos/k_%.c.o: $(UOS_ROOT)/%.c
	@mkdir -p $(dir $@)
	$(RV_CC) $(CFLAGS) -c $< -o $@

$(BUILD)/uos/rv_%.c.o: $(UOS_RV_ROOT)/%.c
	@mkdir -p $(dir $@)
	$(RV_CC) $(CFLAGS) -c $< -o $@

$(BUILD)/uos/rv_%.S.o: $(UOS_RV_ROOT)/%.S
	@mkdir -p $(dir $@)
	$(RV_CC) $(COMMON) -x assembler-with-cpp -c $< -o $@

$(BUILD)/fat32.cpp.o: $(LITE_DIR)/fat32.cpp $(LITE_DIR)/fat32.h
	@mkdir -p $(dir $@)
	$(RV_CXX) $(CXXFLAGS) -c $< -o $@

# The OS itself: the very same main.cpp as the ARM root.
$(BUILD)/main.cpp.o: $(LITE_DIR)/main.cpp $(LITE_DIR)/fat32.h $(LITE_DIR)/unix_abi.h $(LITE_DIR)/rv_sup/rv_bridge.h $(BUILD)/seed_apps_rv.h
	@mkdir -p $(dir $@)
	$(RV_CXX) $(CXXFLAGS) -c $< -o $@

$(ELF): $(UOS_OBJS) $(BUILD)/fat32.cpp.o $(BUILD)/main.cpp.o $(LIB) unix_rv.ld
	$(RV_CXX) $(UOS_OBJS) $(BUILD)/fat32.cpp.o $(BUILD)/main.cpp.o \
	          -Wl,--whole-archive $(LIB) -Wl,--no-whole-archive \
	          $(LDFLAGS) -o $@ -lm
	$(RV_SIZE) -A $@ | grep -E "text|data|bss|stack|heap|vram|Total"

clean:
	rm -rf build-rv-*
