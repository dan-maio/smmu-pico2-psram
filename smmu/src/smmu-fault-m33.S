/*
 * smmu-fault-m33.S - MemManage and HardFault entry for the software MMU.
 *
 * Builds a smmu_exc_t on the main stack (see smmu.h): the order of the
 * pushes below is the order of its fields, from s0 (lowest address) to
 * exc_return. smmu_fault_dispatch() emulates the instruction and changes the
 * saved registers; they are then restored, so a load into r4-r11 or s0-s31
 * reaches the interrupted code.
 *
 * The FP registers are saved only when the faulting instruction is a VFP
 * load/store (first halfword 1110 110x xxxx xxxx); otherwise the slot is
 * left unwritten (about 70 cycles saved). That is safe: the C code follows
 * the AAPCS (s16-s31 preserved), and s0-s15 of an FP context are restored
 * from its exception frame on return. A fault that is not ours continues to
 * smmu_memmanage_unhandled or smmu_hardfault_unhandled with lr = EXC_RETURN
 * and the original stacks, as if they had been the handlers.
 *
 * The handlers go in .after_vectors (µOS++ convention; RAM in the RP2350
 * RAM-exec builds). Define SMMU_NO_HANDLER_NAMES to provide only
 * smmu_memmanage_entry / smmu_hardfault_entry and wire them yourself.
 */

    .syntax unified
    .thumb
    .section .after_vectors, "ax"

    .global smmu_hardfault_entry
    .type smmu_hardfault_entry, %function
    .thumb_func
smmu_hardfault_entry:
#if !defined(SMMU_NO_HANDLER_NAMES)
    .global HardFault_Handler
    .type HardFault_Handler, %function
    .thumb_func
HardFault_Handler:
#endif
    movs    r2, #1
    b       1f

    .global smmu_memmanage_entry
    .type smmu_memmanage_entry, %function
    .thumb_func
smmu_memmanage_entry:
#if !defined(SMMU_NO_HANDLER_NAMES)
    .global MemManage_Handler
    .type MemManage_Handler, %function
    .thumb_func
MemManage_Handler:
#endif
    movs    r2, #0
1:
    mrs     r0, msp                 /* before any push: the frame, if MSP */
    mrs     r1, psp
    mov     r3, lr
    push    {r0-r3}                 /* msp, psp, kind, exc_return */
    push    {r4-r11}                /* r4_r11[8] */
#if defined(__ARM_FP)
    /* Only inspect the faulting instruction for a valid data access violation
     * (MMARVALID | DACCVIOL); an instruction fetch fault or unrelated fault
     * may have an unreadable stacked PC. */
    ldr     r12, =0xE000ED28        /* SCB->CFSR (MMFSR is low byte) */
    ldrb    r12, [r12]
    and     r12, r12, #0x82         /* MMARVALID | DACCVIOL */
    cmp     r12, #0x82
    bne     5f
    tst     r3, #4                  /* the frame: MSP or PSP */
    ite     eq
    moveq   r12, r0
    movne   r12, r1
    ldr     r12, [r12, #24]         /* stacked PC */
    ldrh    r12, [r12]              /* first halfword of the instruction */
    and     r12, r12, #0xFE00
    cmp     r12, #0xEC00
    bne     5f
    vpush   {s0-s31}                /* s[32]; also completes a lazy FP save */
    mov     r0, sp
    bl      smmu_fault_dispatch
    mov     r12, r0
    vpop    {s0-s31}
    b       6f
5:
    sub     sp, sp, #128            /* s[32], not used */
    mov     r0, sp
    bl      smmu_fault_dispatch
    mov     r12, r0
    add     sp, sp, #128
6:
#else
    mov     r0, sp
    bl      smmu_fault_dispatch
    mov     r12, r0
#endif
    pop     {r4-r11}
    pop     {r0-r3}
    mov     lr, r3
    cmp     r12, #0
    bne     2f
    bx      lr                      /* resolved: return to the instruction after */
2:
    cmp     r2, #0
    bne     3f
    b       smmu_memmanage_unhandled
3:
    b       smmu_hardfault_unhandled

    .pool
    .size smmu_memmanage_entry, . - smmu_memmanage_entry
