#!/bin/sh
# shell.sh - Dual-Root Heterogeneous RP2350-UnixMixt Launcher!
#
# Choose which ISA boots as Root Kernel (Core 0 + 2-core SMP default):
#   --root arm     (default) Option 1B: 2x ARM Cortex-M33 SMP <-> Core0 ARM + Core1 Hazard3 RV32
#   --root riscv             Option 1C: 2x Hazard3 RISC-V SMP <-> Core0 Hazard3 + Core1 ARM M33
#
# Usage:
#   ./shell.sh --root arm              # build, flash (or reset) ARM Root (default: 5.5 MB PSRAM swap + SPI1 41.66 MHz)
#   ./shell.sh --root riscv            # build, flash (or reset) RISC-V Root (default: 6.5 MB PSRAM swap + SPI1 41.66 MHz)
#   ./shell.sh --root arm --sdio       # opt-in PIO0 4-bit SDIO @ 41.66 MHz (needs 1 USB power-cycle after SPI)
#   ./shell.sh --root riscv --mux      # RISC-V Root + dynamic split-screen TUI
#   ./shell.sh --root arm --mux        # ARM Root + dynamic split-screen TUI
#   ./shell.sh --root riscv --pty      # RISC-V Root + dynamic Linux PTYs
#   ./shell.sh --root arm --test       # ARM Root, then the two board tests (mux.py --test, test-shell.py)
#   ./shell.sh --test                  # the two board tests on the running board (no build, no flash)
#   ./shell.sh --attach                # attach to already-running board (either root)
#   ./shell.sh --mux                   # attach dynamic TUI to already-running board
#   ./shell.sh --push <file> [REMOTE]  # upload binary/file over UART0 & stay in shell
#   ./shell.sh --pull <REMOTE> [local] # download FAT32 file to host over UART0
#
# Apps on the SD card. By default shell.sh puts NO app there: an app gets
# onto the card only with one of these (built into the image and written at
# every boot), or with --push (copied once, no reflash):
#   --all                              # all apps: the 20 built-in ones + the other apps and libraries
#                                      # CALC, OPER, GUARD, FILES, TPC, TPC-SPLIT, CPPDEMO, CPPEH, UOSAPI, FMAP, BIG, BIGCPP (make in
#                                      # calc/, oper/, guard/, files/, tpc/, tpc-split/, cppdemo/, cppeh/, uosapi/, fmap/, big/, bigcpp/)
#   --apps "hello-arm mat-arm mat-riscv"  # only these built-in apps
#   --app ~/x/myapp-arm.elf            # add your own prebuilt app or library (repeatable)
#   e.g. ./shell.sh --root arm --apps "hello-arm hello-riscv" --app ../myapp-arm.elf
# --root ... --test implies --all (the board tests run the built-in apps).
#
# Flashing: shell.sh flashes only when the built image differs from the one
# it flashed last (root + SHA-256 of the ELF, kept in build/.flashed). If
# nothing changed, it skips the flash but still resets the board over SWD,
# so it boots again and the boot self-test runs; then the terminal / tests.
#   --flash                            # flash anyway (e.g. after run.sh or
#                                      # another tool flashed the board)

set -e
CALLER_DIR="$(pwd)"   # --app paths are relative to where shell.sh is called
cd "$(dirname "$0")"

# The compilers and OpenOCD are the xPacks of package.json, linked into
# xpacks/.bin by `xpm install` (run here if that folder is missing).
XP_BIN="$(pwd)/xpacks/.bin"
if [ ! -x "$XP_BIN/arm-none-eabi-gcc" ] || [ ! -x "$XP_BIN/riscv-none-elf-gcc" ] || [ ! -x "$XP_BIN/openocd" ]; then
  echo "==> xpacks/.bin incomplete: running 'xpm install'..."
  xpm install
fi
PATH="$XP_BIN:$PATH"
export PATH

if [ -z "${DEV:-}" ]; then
  # The XV-Link first: with a second probe plugged in, "ls" of both patterns
  # sorts the names and would give the other board's port.
  DEV=$(ls /dev/serial/by-id/*XV-Link* 2>/dev/null | head -n 1 || true)
  [ -n "$DEV" ] || DEV=$(ls /dev/serial/by-id/*CMSIS-DAP* 2>/dev/null | head -n 1 || true)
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
APPS="none"          # --apps LIST / --all; without them, no built-in app
ALL_APPS=0           # --all
FORCE_FLASH=0        # --flash
EXTRA_APPS=""        # --app FILE..., absolute paths separated by ';'

OPENOCD=${OPENOCD:-$XP_BIN/openocd}     # xPack openocd (package.json)
TOOLS_DIR="tests/rp2350-unix-mixt"   # mux.py, xfer.py, term.py, test-shell.py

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
    --test)
      EXTRA_ACTION="test"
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
    --flash)
      FORCE_FLASH=1
      shift ;;
    --all)
      ALL_APPS=1
      shift ;;
    --apps)
      shift
      APPS="${1:?--apps needs a list, e.g. --apps \"hello-arm mat-arm\"}"
      shift ;;
    --apps=*)
      APPS="${1#--apps=}"
      shift ;;
    --app)
      shift
      APP_FILE="${1:?--app needs a file}"
      case "$APP_FILE" in /*) ;; *) APP_FILE="$CALLER_DIR/$APP_FILE" ;; esac
      [ -f "$APP_FILE" ] || { echo "ERROR: --app: file '$APP_FILE' not found"; exit 1; }
      EXTRA_APPS="${EXTRA_APPS:+$EXTRA_APPS;}$APP_FILE"
      shift ;;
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
      echo "Usage: $0 [--root arm|riscv] [--sdio|--spi] [--sd-mhz N] [--all | --apps "LIST"] [--app FILE]... [--flash] [--dev /dev/ttyACMx] [--attach | --mux | --pty | --test | --push <f> [R] | --pull <R> [l] | --cmd <c>]"
      exit 0 ;;
    *)
      echo "Unknown option: $1 (try --help)"
      exit 1 ;;
  esac
done

# --mux / --pty / --test without --root: attach to the running board (no rebuild).
if [ -n "$EXTRA_ACTION" ] && [ "$ROOT_GIVEN" = 0 ]; then
  MODE="attach"
fi

case "$ROOT_ISA" in
  arm|ARM)       ROOT_ISA="arm" ;;
  riscv|rv|RV32) ROOT_ISA="riscv" ;;
  *) echo "ERROR: --root must be 'arm' or 'riscv' (got '$ROOT_ISA')"; exit 1 ;;
esac

if [ "$MODE" = "flash" ]; then
  if ! command -v "$OPENOCD" >/dev/null 2>&1; then
    echo "ERROR: OpenOCD not found ('$OPENOCD'): run 'xpm install'."
    exit 1
  fi
  if [ "$SD_PIO_SDIO" = "1" ]; then
    SD_MODE_NAME="PIO-SDIO 4-bit"
  else
    SD_MODE_NAME="SPI1"
  fi
  if [ "$ROOT_ISA" = "arm" ]; then
    echo "==> Building ARM Root Kernel (Option 1B, ${SYS_KHZ} kHz, SD ${SD_MODE_NAME} ${SD_SPI_MHZ} MHz)..."
    ELF="$(pwd)/build/arm/rp2350-unix-lite.elf"
  else
    echo "==> Building Hazard3 RISC-V Root Kernel (Option 1C, ${SYS_KHZ} kHz, SD ${SD_MODE_NAME} ${SD_SPI_MHZ} MHz)..."
    ELF="$(pwd)/build/riscv/rp2350-unix-mixt-rv.elf"
  fi
  [ -f build/xpacks/@micro-os-plus/micro-os-plus-iii/CMakeLists.txt ] || scripts/clone-deps.sh
  # --test needs the built-in apps on the card: it implies --all.
  [ "$EXTRA_ACTION" = "test" ] && ALL_APPS=1
  if [ "$ALL_APPS" = 1 ]; then
    # All apps: the built-in ones, plus the standalone examples (built here,
    # .elf apps) and the libraries (libs/: .lib files and their test apps).
    APPS="all"
    for d in calc oper guard files tpc tpc-split cppdemo cppeh uosapi fmap big libs bigcpp; do
      make -s -C "$TOOLS_DIR/$d"
      for f in "$(pwd)/$TOOLS_DIR/$d"/*.elf "$(pwd)/$TOOLS_DIR/$d"/*.lib; do
        [ -e "$f" ] || continue
        EXTRA_APPS="${EXTRA_APPS:+$EXTRA_APPS;}$f"
      done
    done
  fi
  echo "==> Apps on the SD card: built-in '${APPS}'${EXTRA_APPS:+, extra: $(echo "$EXTRA_APPS" | tr ';' '\n' | xargs -n1 basename | tr '\n' ' ')}"
  cmake --preset "$ROOT_ISA" -DSYS_KHZ="$SYS_KHZ" -DSD_SPI_MHZ="$SD_SPI_MHZ" \
        -DSD_PIO_SDIO="$SD_PIO_SDIO" -DINTERACTIVE_SHELL=ON \
        -DAPPS="$APPS" -DEXTRA_APPS="$EXTRA_APPS" >/dev/null
  cmake --build --preset "$ROOT_ISA"

  # Flash only when the image differs from the one flashed last.
  FLASH_STAMP="build/.flashed"
  IMG_ID="${ROOT_ISA} $(sha256sum "$ELF" | cut -d' ' -f1)"
  if [ "$FORCE_FLASH" = 0 ] && [ -f "$FLASH_STAMP" ] && [ "$(cat "$FLASH_STAMP")" = "$IMG_ID" ]; then
    echo "==> Image unchanged since the last flash (root=${ROOT_ISA}): not flashing (--flash forces it); resetting over SWD..."
    # The same two steps as the flash below, without "program": the rescue
    # reset, then halt Core 0 and "reset run" (the boot ROM starts the image,
    # ARM or RISC-V). As there, a RISC-V image takes the Cortex-M33 debug
    # ports away after the reset and OpenOCD exits 1: success is the halt.
    "$OPENOCD" \
      -f interface/cmsis-dap.cfg -c "cmsis-dap vid_pid 0x0416 0x5951" \
      -c "adapter speed 2000" -c "set FLASHSIZE 0x1000000" \
      -c "set RESCUE 1" -c "gdb port disabled" -c "telnet port disabled" -c "tcl port disabled" \
      -f target/rp2350.cfg -c "init; shutdown" >/dev/null 2>&1 || true
    OCD_LOG="${TMPDIR:-/tmp}/rp2350-reset.$$.log"
    "$OPENOCD" \
      -f interface/cmsis-dap.cfg -c "cmsis-dap vid_pid 0x0416 0x5951" \
      -c "adapter speed 2000" -c "set FLASHSIZE 0x1000000" \
      -c "set USE_CORE { cm0 cm1 }" -c "set USE_SMP 0" \
      -c "gdb port disabled" -c "telnet port disabled" -c "tcl port disabled" \
      -f target/rp2350.cfg \
      -c "init" \
      -c "targets rp2350.cm0; halt; mww 0x40120158 0; mww 0x40018004 0x01000000; mww 0x40018004 0; rp2350.cm1 arp_examine" \
      -c "reset run" \
      -c "shutdown" >"$OCD_LOG" 2>&1 || true
    if grep -q "halted" "$OCD_LOG"; then
      echo "==> Board reset (${ROOT_ISA} root): the boot self-test runs again."
    else
      echo "WARNING: the SWD reset failed; the board was not restarted (OpenOCD log follows)"
      cat "$OCD_LOG"
    fi
    rm -f "$OCD_LOG"
  else
    rm -f "$FLASH_STAMP"   # kept only after a verified flash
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
    echo "$IMG_ID" > "$FLASH_STAMP"
    echo "==> Board running (${ROOT_ISA} root)!"
  fi
fi

[ -e "$DEV" ] || { echo "ERROR: serial device $DEV not found"; exit 1; }

if [ "$EXTRA_ACTION" = "mux" ]; then
  exec "$TOOLS_DIR/mux.py" "$DEV"
fi
if [ "$EXTRA_ACTION" = "pty" ]; then
  exec "$TOOLS_DIR/mux.py" --pty "$DEV"
fi
if [ "$EXTRA_ACTION" = "test" ]; then
  # mux.py --test first: it waits for the idle prompt (after a flash the boot
  # self-test runs first) and switches mux mode off again when it ends; then
  # test-shell.py, which expects the plain shell at its prompt.
  TEST_RC=0
  echo "==> Test 1/2: mux.py --test (windows per app, SHM, keyboard, kill)"
  "$TOOLS_DIR/mux.py" --test "$DEV" || TEST_RC=1
  echo "==> Test 2/2: test-shell.py (shell commands, FAT32, apps, line editing)"
  "$TOOLS_DIR/test-shell.py" "$DEV" || TEST_RC=1
  if [ "$TEST_RC" = 0 ]; then
    echo "==> --test: both tests PASS"
  else
    echo "==> --test: FAIL (see the [FAIL] lines above)"
  fi
  exit "$TEST_RC"
fi

echo "==> Connected to ${DEV} (115200 8N1, root=${ROOT_ISA}). Type 'exit' or Ctrl-] to quit."
exec "$TOOLS_DIR/term.py" "$DEV"
