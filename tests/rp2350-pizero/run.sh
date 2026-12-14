#!/bin/sh
# Flash the smmu tests into the Pi-Zero RP2350B and run it, with the OpenOCD and
# board configuration of the µOS++ tests. The results arrive over semihosting
# (and on the UART, GPIO0, 115200 8N1). The log is also saved in
# "$(dirname "$ELF")/run.log".

UOS_TESTS=${UOS_TESTS:-/home/dan/Desktop/micro-os-plu-iii-smp-pr-github/micro-os-plus-iii/tests}
UOS_BUILD=${UOS_BUILD:-$UOS_TESTS/build/cortexm-pico2-pizero-cmake-gcc-debug}
OPENOCD=${OPENOCD:-$UOS_BUILD/xpacks/.bin/openocd}
CFG=$UOS_TESTS/platforms/cortexm-pico2-pizero/openocd.cfg
ELF=${1:-build-p12-150000/smmu-test.elf}
TIMEOUT=${TIMEOUT:-600}

cd "$(dirname "$0")" || exit 1
[ -f "$ELF" ] || { echo "no $ELF: run make first"; exit 1; }

trap 'pkill -P $$ 2>/dev/null' EXIT INT TERM

timeout -k 5 "$TIMEOUT" "$OPENOCD" -f "$CFG" \
  -c "init" \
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
