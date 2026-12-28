# Halt each Hazard3 hart briefly, print its pc and a few CSRs/registers,
# resume it. For a stuck board only. env: VIDPID.
adapter driver cmsis-dap
cmsis-dap vid_pid {*}$::env(VIDPID)
transport select swd
adapter speed 2000
swd newdap rp2350 cpu -expected-id 0x4c013477
dap create rp2350.dap -chain-position rp2350.cpu -adiv6
init
proc dm_w {r v} { rp2350.dap apreg 0xa000 0xd04 [expr {$r*4}]; rp2350.dap apreg 0xa000 0xd0c $v }
proc dm_r {r} { rp2350.dap apreg 0xa000 0xd04 [expr {$r*4}]; return [rp2350.dap apreg 0xa000 0xd0c] }
proc reg {n} { dm_w 0x16 0x700; dm_w 0x17 [expr {0x00220000 | $n}]; for {set i 0} {$i < 20} {incr i} { if {([dm_r 0x16] & 0x1000) == 0} break }; set e [expr {([dm_r 0x16] >> 8) & 7}]; if {$e} { return "err$e" }; return [format %08x [dm_r 0x04]] }
foreach h {0 1} {
  dm_w 0x10 [expr {0x80000001 | ($h << 16)}]
  for {set i 0} {$i < 50} {incr i} { if {([dm_r 0x11] & 0x200)} break }
  dm_w 0x10 [expr {0x00000001 | ($h << 16)}]
  echo "hart $h halted=[expr {([dm_r 0x11] >> 9) & 1}] pc=[reg 0x7b1] mepc=[reg 0x341] mcause=[reg 0x342] mstatus=[reg 0x300] ra=[reg 0x1001] sp=[reg 0x1002] tp=[reg 0x1004] a0=[reg 0x100a] a7=[reg 0x1011]"
  dm_w 0x10 [expr {0x40000001 | ($h << 16)}]
  dm_w 0x10 [expr {0x00000001 | ($h << 16)}]
}
shutdown
