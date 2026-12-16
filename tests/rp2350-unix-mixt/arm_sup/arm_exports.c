/*
 * arm_exports.c - arm_sup's export table for ARM .ELF guest apps.
 *
 * The names are in ../shared/arm_sup_exports.h. Each is declared here as
 * an external object with that linker name (asm label), so the linker
 * takes it from arm_rt.c or newlib; only its address is used (a Thumb
 * function's address has bit 0 set). Word 7 of the vector table points at
 * the table; Core 0 reads it from the arm_sup image.
 */
#include "../shared/arm_sup_exports.h"

#include <stdint.h>

#define ARM_EXP_DECL(s) extern const char arm_exp_##s __asm__ (#s);
ARM_SUP_EXPORTS (ARM_EXP_DECL)
#undef ARM_EXP_DECL

#define ARM_EXP_ONE(s) +1u
#define ARM_EXP_ROW(s) &arm_exp_##s,

const struct
{
  uint32_t    count;
  const void* addr[0u ARM_SUP_EXPORTS (ARM_EXP_ONE)];
} arm_sup_export_tab = { 0u ARM_SUP_EXPORTS (ARM_EXP_ONE),
                         { ARM_SUP_EXPORTS (ARM_EXP_ROW) } };
