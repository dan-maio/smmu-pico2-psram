/*
 * trap.S - fault entry for the software MMU benchmark.
 *
 * MemManage_Handler and HardFault_Handler share one path. g_bench_mode picks
 * how much work the handler does, so the cost of each layer can be measured:
 *
 *   0  bare      skip the faulting instruction: the floor (exception entry,
 *                PC update, return)
 *   1  emulate   save r4-r11, decode, lock, translate, access, unlock
 *   2  emul+fp   as 1, plus save/restore s0-s31 (what the real design does
 *                on a chip with an FPU)
 *
 * The code is in .after_vectors, which the RAM-exec linker script places in
 * SRAM with the rest of the image.
 */

    .syntax unified
    .thumb
    .section .after_vectors, "ax"

    .global HardFault_Handler
    .type HardFault_Handler, %function
    .thumb_func
HardFault_Handler:
    movs    r2, #1                  /* kind: HardFault (escalated) */
    b       bench_trap

    .global MemManage_Handler
    .type MemManage_Handler, %function
    .thumb_func
MemManage_Handler:
    movs    r2, #0                  /* kind: MemManage */

bench_trap:
    tst     lr, #4                  /* which stack holds the frame */
    ite     eq
    mrseq   r0, msp
    mrsne   r0, psp
    ldr     r3, =g_bench_mode
    ldr     r3, [r3]
    cbnz    r3, full

    /* ---- mode 0: skip the instruction ---------------------------------- */
    ldr     r1, [r0, #24]           /* stacked PC */
    ldrh    r3, [r1]
    lsrs    r3, r3, #11
    cmp     r3, #0x1D               /* 0b11101..0b11111: 32-bit encoding */
    ite     hs
    addhs   r1, r1, #4
    addlo   r1, r1, #2
    str     r1, [r0, #24]
    ldr     r1, =0xE000ED28         /* CFSR: clear MMFSR (write 1 to clear) */
    movs    r3, #0xFF
    strb    r3, [r1]
    cbz     r2, 1f
    ldr     r1, =0xE000ED2C         /* HFSR: clear FORCED */
    mov     r3, #0x40000000
    str     r3, [r1]
1:  bx      lr

    /* ---- modes 1 and 2: full emulation path ------------------------------ */
full:
    push    {r2, r4-r11, lr}        /* 10 words: stays 8-byte aligned */
    mov     r1, sp                  /* saved[0] = kind, saved[1..8] = r4-r11 */
    cmp     r3, #2
    bne     2f
    vpush   {s0-s31}
    bl      bench_emulate           /* (frame, saved) */
    vpop    {s0-s31}
    b       3f
2:  bl      bench_emulate
3:  pop     {r2, r4-r11, pc}        /* pc = EXC_RETURN: exception return */

    .pool
