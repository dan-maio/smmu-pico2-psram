/*
 * rv_exports.c - rv_sup's export table for RISC-V .ELF guest apps.
 *
 * The names are in ../../rp2350-unix-mixt/shared/rv_sup_exports.h. Each is
 * declared here as an external object with that linker name (asm label),
 * so the linker takes it from rv_rt.c, libsupc++, libgcc or newlib; only
 * its address is used. The word at RV_SUP_EXPORTS_PTR (rv_sup.ld) points
 * at the table; Core 0 reads it from the rv_sup image.
 */
#include "../../rp2350-unix-mixt/shared/rv_sup_exports.h"

#include <stdint.h>

#define RV_EXP_DECL(s) extern const char rv_exp_##s __asm__ (#s);
RV_SUP_EXPORTS (RV_EXP_DECL)
#undef RV_EXP_DECL

#define RV_EXP_ONE(s) +1u
#define RV_EXP_ROW(s) &rv_exp_##s,

const struct
{
  uint32_t    count;
  const void* addr[0u RV_SUP_EXPORTS (RV_EXP_ONE)];
} rv_sup_export_tab = { 0u RV_SUP_EXPORTS (RV_EXP_ONE), { RV_SUP_EXPORTS (RV_EXP_ROW) } };
