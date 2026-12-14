/*
 * tlb_fault_m33.S - MemManage and HardFault entry veneer for tlb_smmu.
 *
 * Saves r4-r11, MSP/PSP/kind/EXC_RETURN (and s0-s31 only when the faulting
 * instruction is a VFP load/store 0xECxx/0xEDxx) and calls tlb_fault_dispatch().
 * Unhandled faults chain transparently to tlb_memmanage_unhandled /
 * tlb_hardfault_unhandled with original stacks and EXC_RETURN intact.
 */

    .syntax unified
    .thumb
    .section .after_vectors, "ax"

    .global tlb_hardfault_entry
    .type tlb_hardfault_entry, %function
    .thumb_func
tlb_hardfault_entry:
#if !defined(TLB_NO_HANDLER_NAMES)
    .global HardFault_Handler
    .type HardFault_Handler, %function
    .thumb_func
HardFault_Handler:
#endif
    movs    r2, #1
    b       1f

    .global tlb_memmanage_entry
    .type tlb_memmanage_entry, %function
    .thumb_func
tlb_memmanage_entry:
#if !defined(TLB_NO_HANDLER_NAMES)
    .global MemManage_Handler
    .type MemManage_Handler, %function
    .thumb_func
MemManage_Handler:
#endif
    movs    r2, #0
1:
    mrs     r0, msp
    mrs     r1, psp
    mov     r3, lr
    push    {r0-r3}                 /* msp, psp, kind, exc_return */
    push    {r4-r11}                /* r4_r11[8] */
#if defined(__ARM_FP)
    ldr     r12, =0xE000ED28        /* SCB->CFSR (MMFSR low byte) */
    ldrb    r12, [r12]
    and     r12, r12, #0x82         /* MMARVALID | DACCVIOL */
    cmp     r12, #0x82
    bne     5f
    tst     r3, #4                  /* MSP vs PSP */
    ite     eq
    moveq   r12, r0
    movne   r12, r1
    ldr     r12, [r12, #24]         /* stacked PC */
    ldrh    r12, [r12]              /* first halfword */
    and     r12, r12, #0xFE00
    cmp     r12, #0xEC00
    bne     5f
    vpush   {s0-s31}
    mov     r0, sp
    bl      tlb_fault_dispatch
    mov     r12, r0
    vpop    {s0-s31}
    b       6f
5:
    sub     sp, sp, #128            /* unused s[32] slot */
    mov     r0, sp
    bl      tlb_fault_dispatch
    mov     r12, r0
    add     sp, sp, #128
6:
#else
    mov     r0, sp
    bl      tlb_fault_dispatch
    mov     r12, r0
#endif
    pop     {r4-r11}
    pop     {r0-r3}
    mov     lr, r3
    cmp     r12, #0
    bne     2f
    bx      lr
2:
    cmp     r2, #0
    bne     3f
    b       tlb_memmanage_unhandled
3:
    b       tlb_hardfault_unhandled

    .pool
    .size tlb_memmanage_entry, . - tlb_memmanage_entry
