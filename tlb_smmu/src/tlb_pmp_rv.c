/*
 * tlb_pmp_rv.c - Hazard3 RISC-V PMP: the 256 MB trap window for libtlb_smmu_rv.a.
 *
 * Installs, on the calling Hazard3 hart, NAPOT entries that are not locked:
 *   - entry 0: the 256 MB window, no access. PMPCFGM0 (Hazard3) applies it
 *     to M-mode too, without a lock: every access there traps.
 *   - entry 1: the flash, 0x10000000..0x10FFFFFF, read and execute.
 *   - entries 2..6: off; the OS sets them for an app in U-mode.
 *   - entry 7: everything, no access: it hides the chip's hardwired entries
 *     8..10, which open the boot ROM, the peripherals and the SIO to U-mode.
 * Entries 1..7 are for U-mode only: M-mode has access to all that no entry
 * of its own refuses. The order of the bits is R, W, X from bit 2 down
 * (RP2350-E6), not the standard X, W, R.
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

  /* Entries 2..6 stay as they are (a U-mode app's blocks, or off). */
  __asm__ volatile ("csrw pmpaddr0, %0\n\t"
                    "csrw pmpaddr1, %1\n\t"
                    "csrw pmpaddr7, %2\n\t"
                    "csrw pmpcfg0,  %3\n\t"
                    "csrw pmpcfg1,  %4\n\t"
                    "csrsi 0xbd0, 1\n\t" /* PMPCFGM0: entry 0 holds in M-mode too */
                    "fence.i"
                    :
                    : "r"(pmp0), "r"(0x041FFFFFu), "r"(0x1FFFFFFFu), "r"(0x00001D18u),
                      "r"(0x18000000u)
                    : "memory");
  return TLB_OK;
}
