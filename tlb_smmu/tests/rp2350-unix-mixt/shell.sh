#!/bin/sh
# shell.sh - Dual-Root Heterogeneous RP2350-UnixMixt Launcher!
#
# Choose which ISA boots as Root Kernel (Core 0 + 2-core SMP default):
#   --root arm     (default) Option 1B: 2x ARM Cortex-M33 SMP <-> Core0 ARM + Core1 Hazard3 RV32
#   --root riscv             Option 1C: 2x Hazard3 RISC-V SMP <-> Core0 Hazard3 + Core1 ARM M33
#
# Usage:
#   ./shell.sh --root arm              # build, flash ARM Root (default: 7 MB PSRAM + SPI1 41.66 MHz)
#   ./shell.sh --root riscv            # build, flash RISC-V Root (default: 7 MB PSRAM + SPI1 41.66 MHz)
#   ./shell.sh --root arm --sdio       # opt-in PIO0 4-bit SDIO @ 41.66 MHz (needs 1 USB power-cycle after SPI)
#   ./shell.sh --root riscv --mux      # RISC-V Root + dynamic split-screen TUI
#   ./shell.sh --root arm --mux        # ARM Root + dynamic split-screen TUI
#   ./shell.sh --root riscv --pty      # RISC-V Root + dynamic Linux PTYs
#   ./shell.sh --attach                # attach to already-running board (either root)
#   ./shell.sh --mux                   # attach dynamic TUI to already-running board
#   ./shell.sh --push <file> [REMOTE]  # upload binary/file over UART0 & stay in shell
#   ./shell.sh --pull <REMOTE> [local] # download FAT32 file to host over UART0

set -e
cd "$(dirname "$0")"

if [ -z "${DEV:-}" ]; then
  DEV=$(ls /dev/serial/by-id/*XV-Link* /dev/serial/by-id/*CMSIS-DAP* 2>/dev/null | head -n 1 || true)
  [ -n "$DEV" ] || DEV=$(ls /dev/ttyACM* 2>/dev/null | head -n 1 || true)
  [ -n "$DEV" ] || DEV=/dev/ttyACM0
fi
SYS_KHZ=${SYS_KHZ:-250000}
SD_SPI_MHZ=${SD_SPI_MHZ:-42}
SD_PIO_SDIO=${SD_PIO_SDIO:-0}
ROOT_ISA="arm"
MODE="flash"
EXTRA_ACTION=""
ROOT_GIVEN=0
PUSH_ARGS=""

ARM_TOOLCHAIN=${ARM_TOOLCHAIN:-/home/dan/.local/xPacks/@xpack-dev-tools/arm-none-eabi-gcc/15.2.1-1.1.1/.content/bin}
UOS_TESTS=${UOS_TESTS:-/home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii/tests}
UOS_BUILD=${UOS_BUILD:-$UOS_TESTS/build/cortexm-pico2-pizero-cmake-gcc-debug}
OPENOCD=${OPENOCD:-$UOS_BUILD/xpacks/.bin/openocd}
TOOLS_DIR="."   # mux.py, xfer.py, term.py, test-shell.py live here

while [ $# -gt 0 ]; do
  case "$1" in
    --root)
      shift
      ROOT_ISA="${1:-arm}"
      ROOT_GIVEN=1
      shift ;;
    --root=*)
      ROOT_ISA="${1#--root=}"
      ROOT_GIVEN=1
      shift ;;
    -a|--attach)
      MODE="attach"
      shift ;;
    --mux)
      EXTRA_ACTION="mux"
      shift ;;
    --pty)
      EXTRA_ACTION="pty"
      shift ;;
    --push)
      shift
      "$TOOLS_DIR/xfer.py" push "$DEV" "$@"
      MODE="attach"
      break ;;
    --pull)
      shift
      exec "$TOOLS_DIR/xfer.py" pull "$DEV" "$@" ;;
    --cmd)
      shift
      exec "$TOOLS_DIR/xfer.py" cmd "$DEV" "$@" ;;
    --sd-mhz)
      shift
      SD_SPI_MHZ="${1:-42}"
      shift ;;
    --sd-mhz=*)
      SD_SPI_MHZ="${1#--sd-mhz=}"
      shift ;;
    --sdio)
      SD_PIO_SDIO=1
      shift ;;
    --spi)
      SD_PIO_SDIO=0
      shift ;;
    --dev)
      shift
      DEV="${1:-$DEV}"
      shift ;;
    --dev=*)
      DEV="${1#--dev=}"
      shift ;;
    -h|--help)
      echo "Usage: $0 [--root arm|riscv] [--sdio|--spi] [--sd-mhz N] [--dev /dev/ttyACMx] [--attach | --mux | --pty | --push <f> [R] | --pull <R> [l] | --cmd <c>]"
      exit 0 ;;
    *)
      echo "Unknown option: $1 (try --help)"
      exit 1 ;;
  esac
done

# --mux / --pty without --root: attach to the running board (no rebuild).
if [ -n "$EXTRA_ACTION" ] && [ "$ROOT_GIVEN" = 0 ]; then
  MODE="attach"
fi

case "$ROOT_ISA" in
  arm|ARM)       ROOT_ISA="arm" ;;
  riscv|rv|RV32) ROOT_ISA="riscv" ;;
  *) echo "ERROR: --root must be 'arm' or 'riscv' (got '$ROOT_ISA')"; exit 1 ;;
esac

if [ "$MODE" = "flash" ]; then
  if [ "$SD_PIO_SDIO" = "1" ]; then
    SD_MODE_NAME="PIO-SDIO 4-bit"
    SD_SUFFIX="-sdio${SD_SPI_MHZ}"
  elif [ "$SD_SPI_MHZ" != "25" ]; then
    SD_MODE_NAME="SPI1"
    SD_SUFFIX="-spi${SD_SPI_MHZ}"
  else
    SD_MODE_NAME="SPI1"
    SD_SUFFIX=""
  fi
  if [ "$ROOT_ISA" = "arm" ]; then
    echo "==> Building ARM Root Kernel (Option 1B, ${SYS_KHZ} kHz, SD ${SD_MODE_NAME} ${SD_SPI_MHZ} MHz)..."
    BUILD_DIR="build-arm-interactive-${SYS_KHZ}${SD_SUFFIX}"
    PATH="${ARM_TOOLCHAIN}:$PATH" make -C root-arm -j4 SYS_KHZ="$SYS_KHZ" SD_SPI_MHZ="$SD_SPI_MHZ" SD_PIO_SDIO="$SD_PIO_SDIO" INTERACTIVE=1 BUILD="$(pwd)/root-arm/${BUILD_DIR}"
    ELF="$(pwd)/root-arm/${BUILD_DIR}/rp2350-unix-lite.elf"
  else
    echo "==> Building Hazard3 RISC-V Root Kernel (Option 1C, ${SYS_KHZ} kHz, SD ${SD_MODE_NAME} ${SD_SPI_MHZ} MHz)..."
    BUILD_DIR="build-rv-interactive-${SYS_KHZ}${SD_SUFFIX}"
    make -C root-rv -j4 SYS_KHZ="$SYS_KHZ" SD_SPI_MHZ="$SD_SPI_MHZ" SD_PIO_SDIO="$SD_PIO_SDIO" INTERACTIVE=1 BUILD="${BUILD_DIR}"
    ELF="$(pwd)/root-rv/${BUILD_DIR}/rp2350-unix-mixt-rv.elf"
  fi

  echo "==> Flashing ${ELF} (root=${ROOT_ISA}) to Waveshare RP2350-PiZero..."
  # Step 1: Rescue reset brings RP2350 cleanly into ARM bootrom regardless of
  #         whether the board was previously running ARM or Hazard3 RISC-V!
  "$OPENOCD" \
    -f interface/cmsis-dap.cfg -c "cmsis-dap vid_pid 0x0416 0x5951" \
    -c "adapter speed 2000" -c "set FLASHSIZE 0x1000000" \
    -c "set RESCUE 1" -c "gdb port disabled" -c "telnet port disabled" -c "tcl port disabled" \
    -f target/rp2350.cfg -c "init; shutdown" >/dev/null 2>&1 || true

  # Step 2: Program ELF via ARM DAP (RP2350 bootrom reads IMAGE_DEF on reset
  #         and boots either ARM Cortex-M33 or Hazard3 RISC-V automatically!).
  # Success is "Verified OK", not OpenOCD's exit code: after "reset run" a
  # RISC-V image takes the Cortex-M33 debug ports away, OpenOCD then reports
  # "[rp2350.cm1] DP initialisation failed" and exits 1 although the board
  # was flashed and is running.
  OCD_LOG="${TMPDIR:-/tmp}/rp2350-flash.$$.log"
  "$OPENOCD" \
    -f interface/cmsis-dap.cfg -c "cmsis-dap vid_pid 0x0416 0x5951" \
    -c "adapter speed 2000" -c "set FLASHSIZE 0x1000000" \
    -c "set USE_CORE { cm0 cm1 }" -c "set USE_SMP 0" \
    -c "gdb port disabled" -c "telnet port disabled" -c "tcl port disabled" \
    -f target/rp2350.cfg \
    -c "init" \
    -c "targets rp2350.cm0; halt; mww 0x40120158 0; mww 0x40018004 0x01000000; mww 0x40018004 0; rp2350.cm1 arp_examine" \
    -c "reset init" \
    -c "program $ELF verify" \
    -c "reset run" \
    -c "shutdown" >"$OCD_LOG" 2>&1 || true
  if ! grep -q "Verified OK" "$OCD_LOG"; then
    echo "ERROR: flashing failed (OpenOCD log follows)"
    cat "$OCD_LOG"
    rm -f "$OCD_LOG"
    exit 1
  fi
  rm -f "$OCD_LOG"
  echo "==> Board running (${ROOT_ISA} root)!"
fi

[ -e "$DEV" ] || { echo "ERROR: serial device $DEV not found"; exit 1; }

if [ "$EXTRA_ACTION" = "mux" ]; then
  exec "$TOOLS_DIR/mux.py" "$DEV"
fi
if [ "$EXTRA_ACTION" = "pty" ]; then
  exec "$TOOLS_DIR/mux.py" --pty "$DEV"
fi

echo "==> Connected to ${DEV} (115200 8N1, root=${ROOT_ISA}). Type 'exit' or Ctrl-] to quit."
exec "$TOOLS_DIR/term.py" "$DEV"
