/*
 * tlb_pmp_rv.c - Hazard3 RISC-V Locked PMP 256 MB trap window for libtlb_smmu_rv.a.
 *
 * Installs two locked M-mode NAPOT PMP regions on the calling Hazard3 hart:
 *   - pmpaddr0 = 0x19FFFFFF (NAPOT 0x60000000..0x6FFFFFFF), cfg0 = 0x98 (L|NAPOT|---)
 *   - pmpaddr1 = 0x1FFFFFFF (NAPOT 0x00000000..0xFFFFFFFF), cfg1 = 0x9F (L|NAPOT|RWX)
 *
 * Because PMP entry 0 has higher priority than entry 1 and L=1 enforces the
 * rule in Machine Mode, every load/store to 0x60000000..0x6FFFFFFF traps
 * synchronously (mcause = 5 or 7) BEFORE hitting the AHB5 bus.
 */

#include "tlb_internal.h"

int
tlb_mpu_install (void)
{
  if (!tlb_g.ready)
    return TLB_E_INVAL;

  uint32_t base = tlb_g.cfg.window_base;
  uint32_t size = tlb_g.cfg.window_size;
  if (size < 8u || (size & (size - 1u)) != 0u || (base & (size - 1u)) != 0u)
    return TLB_E_INVAL;

  uint32_t pmp0 = (base >> 2) | ((size >> 3) - 1u);
  uint32_t pmp1 = 0x1FFFFFFFu; /* 0x00000000..0xFFFFFFFF */
  uint32_t cfg0 = 0x00009F98u; /* entry0: L|NAPOT|---, entry1: L|NAPOT|RWX */

  __asm__ volatile ("csrw pmpaddr0, %0\n\t"
                    "csrw pmpaddr1, %1\n\t"
                    "csrw pmpcfg0,  %2\n\t"
                    "fence.i"
                    :
                    : "r"(pmp0), "r"(pmp1), "r"(cfg0)
                    : "memory");
  return TLB_OK;
}
