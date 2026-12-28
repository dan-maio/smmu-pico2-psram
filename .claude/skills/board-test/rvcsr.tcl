# Halt hart 1, read its pc/cause and PMP CSRs through the program buffer
# (abstract CSR access gives err2), restore s0, resume. Stuck board only. env: VIDPID.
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
proc wreg {n v} { dm_w 0x04 $v; dm_w 0x17 [expr {0x00230000 | $n}]; for {set i 0} {$i < 20} {incr i} { if {([dm_r 0x16] & 0x1000) == 0} break }; return [expr {([dm_r 0x16] >> 8) & 7}] }
proc csr {c} {
  dm_w 0x20 [expr {($c << 20) | 0x2473}]; dm_w 0x21 0x00100073
  dm_w 0x16 0x700; dm_w 0x17 0x00040000
  for {set i 0} {$i < 20} {incr i} { if {([dm_r 0x16] & 0x1000) == 0} break }
  set e [expr {([dm_r 0x16] >> 8) & 7}]; if {$e} { return "err$e" }
  return [reg 0x1008]
}
dm_w 0x10 0x80010001
for {set i 0} {$i < 50} {incr i} { if {([dm_r 0x11] & 0x200)} break }
dm_w 0x10 0x00010001
set s0 [reg 0x1008]
echo "dpc=[csr 0x7b1] mcause=[csr 0x342] mepc=[csr 0x341] mtval=[csr 0x343] mstatus=[csr 0x300]"
echo "cfg0=[csr 0x3a0] cfg1=[csr 0x3a1] a2=[csr 0x3b2] a3=[csr 0x3b3] a4=[csr 0x3b4] a5=[csr 0x3b5] a6=[csr 0x3b6] a7=[csr 0x3b7]"
wreg 0x1008 0x$s0
echo "s0 back=[reg 0x1008] (was $s0)"
dm_w 0x10 0x40010001
dm_w 0x10 0x00010001
shutdown
