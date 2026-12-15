#!/bin/sh
# shell.sh - Build, flash, and open the live interactive RP2350-UnixLite shell
#            (`rp2350-arm:/# `) right in your terminal!
#
# Usage:
#   ./shell.sh                           # build, flash, and open interactive shell
#   ./shell.sh --attach                  # attach directly to already-running board
#   ./shell.sh --mux                     # dynamic split-screen TUI (root + N app panes)
#   ./shell.sh --pty [--slots N]         # Linux PTYs (/tmp/rp2350-root + dynamic tty1..N)
#   ./shell.sh --mux-test                # automated dynamic PTY + 3-app SMP hardware test
#   ./shell.sh --test                    # build, flash, and run UART0 shell test
#   ./shell.sh --push <file> [REMOTE]    # upload to FAT32 over UART0, then stay in shell!
#   ./shell.sh --pull <REMOTE> [local]   # download FAT32 file to host over UART0
#   ./shell.sh --cmd "<shell command>"   # run one shell command over UART0
#   DEV=/dev/ttyACM0 ./shell.sh          # override serial device

set -e
cd "$(dirname "$0")"

DEV=${DEV:-/dev/ttyACM0}
SYS_KHZ=${SYS_KHZ:-250000}
BUILD="build-interactive-${SYS_KHZ}"
ELF="${BUILD}/rp2350-unix-lite.elf"
TOOLCHAIN=${TOOLCHAIN:-/home/dan/.local/xPacks/@xpack-dev-tools/arm-none-eabi-gcc/15.2.1-1.1.1/.content/bin}
UOS_TESTS=${UOS_TESTS:-/home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii/tests}
UOS_BUILD=${UOS_BUILD:-$UOS_TESTS/build/cortexm-pico2-pizero-cmake-gcc-debug}
OPENOCD=${OPENOCD:-$UOS_BUILD/xpacks/.bin/openocd}
CFG="$UOS_TESTS/platforms/cortexm-pico2-pizero/openocd.cfg"

MODE="flash"
case "${1:-}" in
  -a|--attach) MODE="attach" ;;
  -t|--test)   MODE="test" ;;
  --mux)
    exec ./mux.py "$DEV" ;;
  --pty)
    shift
    exec ./mux.py --pty "$@" "$DEV" ;;
  --mux-test)
    exec ./mux.py --test "$DEV" ;;
  --push)
    shift
    ./xfer.py push "$DEV" "$@"
    MODE="attach" ;;
  --pull)
    shift
    exec ./xfer.py pull "$DEV" "$@" ;;
  --cmd)
    shift
    exec ./xfer.py cmd "$DEV" "$@" ;;
  -h|--help)
    echo "Usage: $0 [--attach | --mux | --pty | --mux-test | --test | --push <file> [REMOTE] | --pull <REMOTE> [local] | --cmd <cmd>]"
    exit 0 ;;
esac

if [ "$MODE" != "attach" ]; then
  echo "==> Building interactive RP2350-UnixLite (${SYS_KHZ} kHz)..."
  PATH="${TOOLCHAIN}:$PATH" make -j4 SYS_KHZ="$SYS_KHZ" INTERACTIVE=1 BUILD="$BUILD"

  echo "==> Flashing ${ELF} to Waveshare RP2350-PiZero..."
  "$OPENOCD" -f "$CFG" \
    -c "init" \
    -c "targets rp2350.cm0; halt; mww 0x40120158 0; mww 0x40018004 0x01000000; mww 0x40018004 0; rp2350.cm1 arp_examine" \
    -c "reset init" \
    -c "program $ELF verify" \
    -c "reset run" \
    -c "shutdown" >/dev/null 2>&1
  echo "==> Board running!"
  sleep 1
fi

[ -e "$DEV" ] || { echo "ERROR: serial device $DEV not found"; exit 1; }

if [ "$MODE" = "test" ]; then
  exec ./test-shell.py "$DEV"
fi

echo "==> Connected to ${DEV} (115200 8N1). Type 'exit' or press Ctrl-] to quit."
exec python3 -c '
import fcntl, os, select, sys, termios, tty

dev = sys.argv[1]
try:
    sfd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    fcntl.ioctl(sfd, termios.TIOCEXCL)
except OSError as e:
    sys.stderr.write(f"ERROR: cannot exclusively open {dev}: {e} (another terminal open?)\n")
    sys.exit(1)
sattr = termios.tcgetattr(sfd)
sattr[0] = 0
sattr[1] = 0
sattr[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
sattr[3] = 0
sattr[4] = termios.B115200
sattr[5] = termios.B115200
sattr[6][termios.VMIN] = 0
sattr[6][termios.VTIME] = 0
termios.tcsetattr(sfd, termios.TCSANOW, sattr)

tfd = sys.stdin.fileno()
is_tty = os.isatty(tfd)
old_tty = termios.tcgetattr(tfd) if is_tty else None
try:
    if is_tty:
        tty.setraw(tfd)
    os.write(sfd, b"\r")
    tail = b""
    while True:
        r, _, _ = select.select([tfd, sfd], [], [], 0.2)
        if sfd in r:
            try:
                data = os.read(sfd, 4096)
                if data:
                    os.write(sys.stdout.fileno(), data)
                    tail = (tail + data)[-64:]
                    if b"bye! (shell exiting)" in tail:
                        break
            except BlockingIOError:
                pass
        if tfd in r:
            ch = os.read(tfd, 64)
            if not ch:
                break
            if b"\x1d" in ch:
                break
            os.write(sfd, ch)
finally:
    if is_tty and old_tty is not None:
        termios.tcsetattr(tfd, termios.TCSADRAIN, old_tty)
    os.close(sfd)
    os.write(sys.stdout.fileno(), b"\r\n==> Disconnected.\r\n")
' "$DEV"
