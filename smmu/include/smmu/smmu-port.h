/*
 * smmu-port.h - the hooks a platform or an RTOS provides to the software MMU.
 *
 * Every hook has a weak default in smmu-port-default.c, good for a single
 * core bare-metal program on any Cortex-M33. Override the ones that differ:
 *
 *  - smmu_port_cpu_id():          SMP: the core index (0..SMMU_MAX_CPUS-1).
 *  - smmu_port_lock()/unlock():   SMP: a spinlock all cores agree on (the
 *                                 default is an LDREX/STREX word, which needs
 *                                 a global exclusive monitor on the SRAM;
 *                                 the RP2350 port uses a SIO spinlock).
 *  - smmu_port_current_space():   RTOS: the address space of the thread now
 *                                 running on this core.
 *  - smmu_port_panic():           what to do with an unrecoverable fault.
 *
 * All hooks are called from the fault handler, so they must not access the
 * virtual window, must not block, and must not call the RTOS scheduler.
 */

#ifndef SMMU_SMMU_PORT_H_
#define SMMU_SMMU_PORT_H_

#include <smmu/smmu.h>

#ifdef __cplusplus
extern "C"
{
#endif

unsigned smmu_port_cpu_id (void);

/* Take the global smmu lock with local interrupts masked; return the state to
 * restore (PRIMASK). It need not be recursive: the library never nests it. */
uint32_t smmu_port_lock (void);
void smmu_port_unlock (uint32_t state);

/* NULL means: only the global space. */
smmu_space_t* smmu_port_current_space (void);

/* Never returns. info may be NULL. */
void smmu_port_panic (const smmu_fault_info_t* info, const char* why)
    __attribute__ ((noreturn));

/* Where the fault stubs go when a MemManage fault or a HardFault is not a
 * window access. The defaults call smmu_port_panic(). An RTOS normally points
 * smmu_hardfault_unhandled at its own HardFault handler (semihosting BKPT
 * handling, crash dumps). Entered as exception handlers: lr is EXC_RETURN and
 * the registers are those of the faulting context. */
void smmu_memmanage_unhandled (void);
void smmu_hardfault_unhandled (void);

#ifdef __cplusplus
}
#endif

#endif /* SMMU_SMMU_PORT_H_ */
