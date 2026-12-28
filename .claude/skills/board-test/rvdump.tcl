# Dump N words from ADDR over the RISC-V DM system bus, in one burst
# (sbautoincrement, sbreadondata), no hart halted. env: VIDPID ADDR N.
# Prints one hex word per line.
adapter driver cmsis-dap
cmsis-dap vid_pid {*}$::env(VIDPID)
transport select swd
adapter speed 4000
swd newdap rp2350 cpu -expected-id 0x4c013477
dap create rp2350.dap -chain-position rp2350.cpu -adiv6
init
proc dm_w {r v} { rp2350.dap apreg 0xa000 0xd04 [expr {$r*4}]; rp2350.dap apreg 0xa000 0xd0c $v }
dm_w 0x10 1
dm_w 0x38 0x15f000
dm_w 0x39 $::env(ADDR)
rp2350.dap apreg 0xa000 0xd04 [expr {0x3c*4}]
for {set i 0} {$i < $::env(N)} {incr i} { echo [format %08x [rp2350.dap apreg 0xa000 0xd0c]] }
shutdown
