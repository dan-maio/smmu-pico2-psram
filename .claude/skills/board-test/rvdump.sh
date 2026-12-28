#!/bin/bash
# rvdump.sh VIDPID ADDR N OUT: N words from ADDR (RISC-V system bus burst) into the binary file OUT.
D=$(dirname "$(readlink -f "$0")")
export PATH=$HOME/Downloads/cortex-m33/cortex-m33-pico2/xpacks/.bin:$PATH
VIDPID="$1" ADDR=$2 N=$3 openocd -f $D/rvdump.tcl 2>&1 | grep -E '^[0-9a-f]{8}$' \
  | python3 -c "import sys,struct; open('$4','wb').write(b''.join(struct.pack('<I',int(l,16)) for l in sys.stdin))"
