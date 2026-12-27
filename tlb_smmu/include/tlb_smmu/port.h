/*
 * port.h - platform & RTOS porting hooks for tlb_smmu.
 */

#ifndef TLB_SMMU_PORT_H_
#define TLB_SMMU_PORT_H_

#include <stdbool.h>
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

/* The SD card's lock (backend_sd*.cpp), taken after tlb_port_lock (). */
uint32_t tlb_port_sd_lock (void);
void     tlb_port_sd_unlock (uint32_t saved);
/* An app that faulted while this core held the card's lock (a file transfer
 * from its buffer): tlb_port_sd_held () says so, tlb_port_sd_recover () gives
 * the lock back, with interrupts on again where the trap returns, and the
 * next transfer initialises the card again first (tlb_sd_reset_req). */
bool     tlb_port_sd_held (void);
void     tlb_port_sd_recover (void);
extern volatile uint32_t tlb_sd_reset_req;

/* Current CPU core index (0 .. TLB_MAX_CPUS - 1). */
unsigned tlb_port_cpu_id (void);

/* Return the active private address space for the current thread on this core,
 * or NULL to use the global kernel space. Called with tlb_port_lock() held. */
struct tlb_space* tlb_port_current_space (void);

/* Fatal unresolved fault hook (only called if segv_hook is NULL or returns 0). */
__attribute__ ((noreturn)) void tlb_port_panic (const struct tlb_fault_info* info,
                                                const char* msg);

/* A fault no one could serve, taken in thread mode. The system may end just
 * the app that did it: fill entry, stack and arg[] and return true, and the
 * trap returns into entry (arg[0], arg[1], arg[2]) with interrupts on. On
 * RISC-V the stack does not change: entry must move sp itself (arg[0] is
 * the stack). Weak: false, and the fault is reported and stops the system.
 * Called in the trap, without tlb_port_lock (). */
typedef struct tlb_app_fault
{
  uint32_t    pc, lr, sp;
  uint32_t    va;       /* the address, if has_va */
  bool        has_va;
  bool        write;
  bool        overflow; /* the stack limit was hit (ARM PSPLIM) */
  bool        irq_on;   /* interrupts were enabled where it faulted */
  const char* what;     /* a static string */
  uint32_t    entry, stack, arg[3];
} tlb_app_fault_t;
bool tlb_port_app_fault (tlb_app_fault_t* f);

/* An access of code in user mode outside what the MPU/PMP now allows:
 * 0 not its memory, 1 its memory but the fault is real, 2 its memory, now
 * allowed: run the instruction again; RISC-V: 3 the OS's data it may use,
 * the access is emulated; 4 a load of it that reads 0. Weak: 0. */
int tlb_port_user_access (uint32_t va, uint32_t size, bool write);

/* Cortex-M, code in user mode: an access outside the window the OS makes
 * for it (true; *v the value read or to write; size 0: is va one of
 * those, v null). Weak: false. */
bool tlb_port_user_mem (uint32_t va, uint32_t size, bool write, uint32_t* v);

/* Code in user mode ran into code it may not run (Cortex-M: the exception
 * frame; RISC-V: the trap frame, x[0] the pc): true if the OS makes that
 * call for it (the frame now leads there). Weak: false. */
bool tlb_port_user_call (uint32_t* frame);

/* RISC-V, code in U-mode ran an illegal instruction (a CSR of M-mode):
 * true if the OS did it for it (x[0] past it). Weak: false. */
bool tlb_port_user_csr (uint32_t* x);

/* Cortex-M: the same, from the exception frame; on true the fault status is
 * cleared, PSP and *exc_return lead into the app's ending. Weak: false. */
bool tlb_port_arm_app_fault (uint32_t* frame, uint32_t* exc_return, const char* what,
                             bool has_va, uint32_t va, bool write);

/* Weak unhandled exception chain targets called from tlb_fault_m33.S. */
void tlb_memmanage_unhandled (void);
void tlb_hardfault_unhandled (void);

#ifdef __cplusplus
}
#endif

#endif /* TLB_SMMU_PORT_H_ */
