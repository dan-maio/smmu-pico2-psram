#!/bin/bash
# rvwords.sh VIDPID ADDR N: N words from ADDR over the RISC-V DM system bus, one hex per line.
D=$(dirname "$(readlink -f "$0")")
export PATH=$HOME/Downloads/cortex-m33/cortex-m33-pico2/xpacks/.bin:$PATH
VIDPID="$1" ADDR=$2 N=$3 openocd -f $D/rvmem.tcl 2>&1 | awk '/^M /{print $3}'
