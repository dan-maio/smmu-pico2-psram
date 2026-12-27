/*
 * tlb_pmp_rv.c - Hazard3 RISC-V PMP: the 256 MB trap window for libtlb_smmu_rv.a.
 *
 * Installs, on the calling Hazard3 hart, NAPOT entries (the only kind it
 * has) that are not locked:
 *   - entry 0: the 256 MB window, no access. PMPCFGM0 (Hazard3) applies it
 *     to M-mode too, without a lock: every access there traps.
 *   - entry 1: the start of the flash up to __uos_gated_end (unix_rv.ld: a
 *     power of two), µOS++'s code, no access: an app in U-mode that calls
 *     it traps, and the OS makes the call (the gate). Off without it.
 *   - entries 2..5: off; the OS sets them for an app in U-mode.
 *   - entry 6: the flash, 0x10000000..0x10FFFFFF, read and execute.
 *   - entry 7: everything, no access: it hides the chip's hardwired entries
 *     8..10, which open the boot ROM, the peripherals and the SIO to U-mode.
 * Entries 1..7 are for U-mode only: M-mode has access to all that no entry
 * of its own refuses. The order of the bits is R, W, X from bit 2 down
 * (RP2350-E6), not the standard X, W, R.
 */

#include "tlb_internal.h"

extern char __uos_gated_end[] __attribute__ ((weak));

int
tlb_mpu_install (void)
{
  if (!tlb_g.ready)
    return TLB_E_INVAL;

  uint32_t base = tlb_g.cfg.window_base;
  uint32_t size = tlb_g.cfg.window_size;
  if (size < 8u || (size & (size - 1u)) != 0u || (base & (size - 1u)) != 0u)
    return TLB_E_INVAL;

  uint32_t       pmp0 = (base >> 2) | ((size >> 3) - 1u);
  const uint32_t gate = __uos_gated_end ? (uint32_t)(uintptr_t)__uos_gated_end - 0x10000000u : 0u;
  const uint32_t pmp1 = (0x10000000u >> 2) | ((gate >> 3) - 1u);
  const uint32_t cfg1 = (gate >= 32u && (gate & (gate - 1u)) == 0u) ? 0x18u : 0u;

  /* Entries 2..5: off. */
  __asm__ volatile ("csrw pmpaddr0, %0\n\t"
                    "csrw pmpaddr1, %1\n\t"
                    "csrw pmpaddr6, %2\n\t"
                    "csrw pmpaddr7, %3\n\t"
                    "csrw pmpcfg0,  %4\n\t"
                    "csrw pmpcfg1,  %5\n\t"
                    "csrsi 0xbd0, 1\n\t" /* PMPCFGM0: entry 0 holds in M-mode too */
                    "fence.i"
                    :
                    : "r"(pmp0), "r"(pmp1), "r"(0x041FFFFFu), "r"(0x1FFFFFFFu), "r"(0x18u | (cfg1 << 8)),
                      "r"(0x181D0000u)
                    : "memory");
  return TLB_OK;
}
