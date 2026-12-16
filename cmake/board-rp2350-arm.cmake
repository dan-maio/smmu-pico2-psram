# micro-os-plus::board for the ARM root: 2x Cortex-M33 on the RP2350
# (Waveshare RP2350-PiZero), with the kernel's cortexm-pico2 platform files.
# The same file set as the rp2350-unix-lite Makefile.

set (_p "${UOS_KERNEL_DIR}/tests/platforms/cortexm-pico2")

add_library (board-rp2350-arm-interface INTERFACE EXCLUDE_FROM_ALL)

target_include_directories (board-rp2350-arm-interface INTERFACE "${_p}/include")

target_sources (
  board-rp2350-arm-interface
  INTERFACE "${_p}/glue/multicore.cpp"
            "${_p}/glue/psram.cpp"
            "${_p}/glue/uart.cpp"
            "${_p}/src/clocks.cpp"
            "${_p}/src/led.cpp"
            "${_p}/src/init-fini-stubs.c"
            "${_p}/src/boot.S"
            "${_p}/src/interrupt-vectors.S"
            "${UOS_KERNEL_DIR}/tests/board-tests/cortexm/syscalls.c"
)

target_compile_definitions (
  board-rp2350-arm-interface
  INTERFACE "OS_USE_OS_APP_CONFIG_H"
            "__ARM_ARCH_8M_MAIN__"
            "SEMIHOST"
            "PICO2_UART_TX_PIN=0"
            "PICO2_UART_RX_PIN=1"
            "PICO2_PSRAM_CS_PIN=47"
            "PICO2_LED_PIN=5"
            "PICO2_SYS_CLK_KHZ=${SYS_KHZ}"
)

set (_cpu -mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16)
target_compile_options (board-rp2350-arm-interface INTERFACE ${_cpu} -fsigned-char)
target_link_options (board-rp2350-arm-interface INTERFACE ${_cpu})

target_link_libraries (
  board-rp2350-arm-interface
  INTERFACE micro-os-plus::iii micro-os-plus::cortexm-rp2350
            micro-os-plus::soc-rp2350
)

add_library (micro-os-plus::board ALIAS board-rp2350-arm-interface)
