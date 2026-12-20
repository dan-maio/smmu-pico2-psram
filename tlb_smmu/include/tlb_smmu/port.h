/*
 * port.h - platform & RTOS porting hooks for tlb_smmu.
 */

#ifndef TLB_SMMU_PORT_H_
#define TLB_SMMU_PORT_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct tlb_space;
struct tlb_fault_info;

/* Acquire global tlb_smmu spinlock + mask local IRQs. Returns saved PRIMASK. */
uint32_t tlb_port_lock (void);

/* Release global tlb_smmu spinlock + restore PRIMASK. */
void tlb_port_unlock (uint32_t saved);

/* Current CPU core index (0 .. TLB_MAX_CPUS - 1). */
unsigned tlb_port_cpu_id (void);

/* Return the active private address space for the current thread on this core,
 * or NULL to use the global kernel space. Called with tlb_port_lock() held. */
struct tlb_space* tlb_port_current_space (void);

/* Fatal unresolved fault hook (only called if segv_hook is NULL or returns 0). */
__attribute__ ((noreturn)) void tlb_port_panic (const struct tlb_fault_info* info,
                                                const char* msg);

/* Weak unhandled exception chain targets called from tlb_fault_m33.S. */
void tlb_memmanage_unhandled (void);
void tlb_hardfault_unhandled (void);

/* Weak ARM UsageFault hook: receives the stacked exception frame
 * (r0,r1,r2,r3,r12,lr,pc,xPSR,...).  Return non-zero if handled (for
 * example a code-VMEM page-in, in which case the hook must clear the
 * fault status bit); zero chains to the normal fault report.  A board/OS
 * can override this symbol. */
int tlb_usagefault_hook (unsigned long* frame);

/* Weak RISC-V code-VMEM hook, called before the data-SMMU emulator for
 * illegal-instruction / breakpoint exceptions.  Return non-zero if handled
 * (leave mepc unchanged so the instruction retries).  tlb_emulate_rv.c
 * supplies a zero-returning weak default; the OS may override it. */
int tlb_code_fault_rv (uintptr_t pc, uint64_t mcause);

#ifdef __cplusplus
}
#endif

#endif /* TLB_SMMU_PORT_H_ */
