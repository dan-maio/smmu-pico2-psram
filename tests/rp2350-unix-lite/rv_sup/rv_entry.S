/*
 * rv_entry.S - Hazard3 RISC-V Core 1 trap handler, startup, and cooperative
 *              multi-task context switcher (for 2-4 simultaneous RV32 apps!).
 */

.option norvc

.section .rv_trap, "ax"
.align 2
.globl rv_trap_entry
rv_trap_entry:
    /* On the trap stack (mscratch), never on the task's: its stack may be
     * the one that overflowed into its guard. */
    csrrw sp, mscratch, sp
    addi sp, sp, -144
    sw   x1,    4(sp)
    sw   x3,   12(sp)
    sw   x4,   16(sp)
    sw   x5,   20(sp)
    sw   x6,   24(sp)
    sw   x7,   28(sp)
    sw   x8,   32(sp)
    sw   x9,   36(sp)
    sw   x10,  40(sp)
    sw   x11,  44(sp)
    sw   x12,  48(sp)
    sw   x13,  52(sp)
    sw   x14,  56(sp)
    sw   x15,  60(sp)
    sw   x16,  64(sp)
    sw   x17,  68(sp)
    sw   x18,  72(sp)
    sw   x19,  76(sp)
    sw   x20,  80(sp)
    sw   x21,  84(sp)
    sw   x22,  88(sp)
    sw   x23,  92(sp)
    sw   x24,  96(sp)
    sw   x25, 100(sp)
    sw   x26, 104(sp)
    sw   x27, 108(sp)
    sw   x28, 112(sp)
    sw   x29, 116(sp)
    sw   x30, 120(sp)
    sw   x31, 124(sp)

    sw   zero,  0(sp)         /* regs[0] = 0 */
    csrr t0, mscratch
    sw   t0,    8(sp)         /* regs[2] = original sp */
    csrr t0, mepc
    sw   t0,  128(sp)         /* regs[32] = mepc */
    csrr t0, mcause
    sw   t0,  132(sp)         /* regs[33] = mcause */

    mv   a0, sp
    call rv_trap_handler

    lw   t0,  128(sp)
    csrw mepc, t0
    lw   x1,    4(sp)
    lw   x3,   12(sp)
    lw   x4,   16(sp)
    lw   x5,   20(sp)
    lw   x6,   24(sp)
    lw   x7,   28(sp)
    lw   x8,   32(sp)
    lw   x9,   36(sp)
    lw   x10,  40(sp)
    lw   x11,  44(sp)
    lw   x12,  48(sp)
    lw   x13,  52(sp)
    lw   x14,  56(sp)
    lw   x15,  60(sp)
    lw   x16,  64(sp)
    lw   x17,  68(sp)
    lw   x18,  72(sp)
    lw   x19,  76(sp)
    lw   x20,  80(sp)
    lw   x21,  84(sp)
    lw   x22,  88(sp)
    lw   x23,  92(sp)
    lw   x24,  96(sp)
    lw   x25, 100(sp)
    lw   x26, 104(sp)
    lw   x27, 108(sp)
    lw   x28, 112(sp)
    lw   x29, 116(sp)
    lw   x30, 120(sp)
    lw   x31, 124(sp)
    addi t0, sp, 144
    csrw mscratch, t0         /* the trap stack again */
    lw   t0,   20(sp)
    lw   sp,    8(sp)
    mret

.section .rv_start, "ax"
.globl rv_start
rv_start:
    /* Disable machine interrupts, install direct trap vector at rv_trap_entry (RV_SUP_BASE). */
    csrci mstatus, 8
    la    t0, rv_trap_entry
    csrw  mtvec, t0

    /* Install Hazard3 Locked PMP window blocking 0x60000000 - 0x6FFFFFFF (256 MB)
     * in M-mode so every load/store/AMO traps synchronously BEFORE the AHB5 bus!
     *   pmpaddr0 = 0x19FFFFFF (NAPOT 0x60000000..0x6FFFFFFF), cfg0 = 0x98 (L|NAPOT|---)
     * Entry 1: the running task's stack guard (rv_sup.c), unlocked, which
     * PMPCFGM0 applies to M-mode. Anything else matches no entry: allowed.
     */
    li    t0, 0x19FFFFFF
    csrw  pmpaddr0, t0
    li    t0, 0x00000098
    csrw  pmpcfg0, t0
    csrsi 0xbd0, 2            /* PMPCFGM0: entry 1 (a task's stack guard) holds in M-mode */
    li    t0, 0x2007F600      /* RV_TRAP_STACK_TOP */
    csrw  mscratch, t0
    fence.i

    /* Clear supervisor .bss */
    la    t0, __rv_bss_start
    la    t1, __rv_bss_end
1:
    bgeu  t0, t1, 2f
    sw    zero, 0(t0)
    addi  t0, t0, 4
    j     1b
2:
    call  rv_sup_main
3:
    wfi
    j     3b

.text
/* void rv_ctx_switch (uint32_t** old_sp, uint32_t* new_sp) */
.globl rv_ctx_switch
rv_ctx_switch:
    addi sp, sp, -56
    sw   ra,   0(sp)
    sw   s0,   4(sp)
    sw   s1,   8(sp)
    sw   s2,  12(sp)
    sw   s3,  16(sp)
    sw   s4,  20(sp)
    sw   s5,  24(sp)
    sw   s6,  28(sp)
    sw   s7,  32(sp)
    sw   s8,  36(sp)
    sw   s9,  40(sp)
    sw   s10, 44(sp)
    sw   s11, 48(sp)
    sw   sp,   0(a0)

    mv   sp, a1
    lw   ra,   0(sp)
    lw   s0,   4(sp)
    lw   s1,   8(sp)
    lw   s2,  12(sp)
    lw   s3,  16(sp)
    lw   s4,  20(sp)
    lw   s5,  24(sp)
    lw   s6,  28(sp)
    lw   s7,  32(sp)
    lw   s8,  36(sp)
    lw   s9,  40(sp)
    lw   s10, 44(sp)
    lw   s11, 48(sp)
    addi sp, sp, 56
    ret

/* Initial entry trampoline for each newly launched RV32 app, on its own
 * stack: s3 = slot. rv_task_run (rv_sup.c) runs the constructors, the app
 * and the destructors, then rv_task_finish. */
.globl rv_task_trampoline
rv_task_trampoline:
    mv   a0, s3
    call rv_task_run
    /* never returns */
1:  j    1b

/* User mode (exec -u), in flash. rv_user_enter (entry, api, arg):
 * app_entry (api, arg) in U-mode; its return lands on rv_user_ret, which it
 * may not run: the fault ends the task with a0 (rv_user_trap). A call into
 * the supervisor faults the same way and runs in M-mode (the gate); it
 * returns through rv_user_drop, back to U-mode. Interrupts off while mepc
 * is set: a trap would overwrite it. */
.section .xip_text, "ax"
.globl rv_user_enter
rv_user_enter:
    csrci mstatus, 8
    csrw  mepc, a0
    mv    a0, a1
    mv    a1, a2
    la    ra, rv_user_ret
    j     1f

.globl rv_user_ret
rv_user_ret:
    unimp

.globl rv_user_drop
rv_user_drop:
    csrci mstatus, 8
    la    t0, g_cur_slot
    lw    t0, 0(t0)
    slli  t0, t0, 2
    la    t1, g_ura
    add   t1, t1, t0
    lw    t1, 0(t1)
    csrw  mepc, t1
1:
    li    t0, 0x1800        /* MPP: U-mode */
    csrc  mstatus, t0
    li    t0, 0x80          /* MPIE: interrupts on again */
    csrs  mstatus, t0
    mret
