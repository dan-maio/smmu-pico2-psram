#!/bin/sh
# Flash and run rp2350-unix-lite on Waveshare RP2350-PiZero via OpenOCD.

UOS_TESTS=${UOS_TESTS:-/home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii/tests}
UOS_BUILD=${UOS_BUILD:-$UOS_TESTS/build/cortexm-pico2-pizero-cmake-gcc-debug}
OPENOCD=${OPENOCD:-$UOS_BUILD/xpacks/.bin/openocd}
CFG=$UOS_TESTS/platforms/cortexm-pico2-pizero/openocd.cfg
ELF=${1:-build-250000/rp2350-unix-lite.elf}
TIMEOUT=${TIMEOUT:-120}

cd "$(dirname "$0")" || exit 1
[ -f "$ELF" ] || { echo "no $ELF: run make first"; exit 1; }

trap 'pkill -P $$ 2>/dev/null' EXIT INT TERM

timeout -k 5 "$TIMEOUT" "$OPENOCD" -f "$CFG" \
  -c "init" \
  -c "targets rp2350.cm0; halt; mww 0x40120158 0; mww 0x40018004 0x01000000; mww 0x40018004 0; rp2350.cm1 arp_examine" \
  -c "reset init" \
  -c "program $ELF verify" \
  -c "reset init" \
  -c "targets rp2350.cm0" \
  -c "arm semihosting enable" \
  -c "resume" 2>&1 | tee "$(dirname "$ELF")/run.log" | while IFS= read -r line; do
    printf '%s\n' "$line"
    case "$line" in
      *"RESULT: "*) sleep 1; pkill -P $$ -f "$OPENOCD" 2>/dev/null ;;
    esac
  done

grep -q "RESULT: PASS" "$(dirname "$ELF")/run.log"
