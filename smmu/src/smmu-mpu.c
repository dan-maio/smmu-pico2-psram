/*
 * smmu-mpu.c - the trap window: two overlapping ARMv8-M MPU regions.
 *
 * ARMv8-M (DDI0553, rule RLLLP) faults every access whose address matches
 * more than one enabled region, privileged or not. The two regions cover the
 * same range, so every load and store to the window raises a precise
 * MemManage fault (DACCVIOL, MMFAR valid), and nothing is ever accessed
 * there. Execute-never is set: instruction fetch from the window cannot be
 * emulated anyway.
 */

#include "smmu-internal.h"

#define REG32(a) (*(volatile uint32_t*)(a))
#define SCB_SHCSR 0xE000ED24u
#define SCB_SHPR1 0xE000ED18u
#define MPU_TYPE 0xE000ED90u
#define MPU_CTRL 0xE000ED94u
#define MPU_RNR 0xE000ED98u
#define MPU_RBAR 0xE000ED9Cu
#define MPU_RLAR 0xE000EDA0u

int
smmu_mpu_install (void)
{
  const smmu_config_t* c = &smmu_g.cfg;
  uint32_t dregion = (REG32 (MPU_TYPE) >> 8) & 0xFFu;
  if (!smmu_g.ready || c->mpu_region + 1u >= dregion)
    return SMMU_E_INVAL;

  uint32_t base = c->window_base & ~31u;
  uint32_t limit = (c->window_base + c->window_size - 1u) & ~31u;

  uint32_t pm;
  __asm__ volatile ("mrs %0, primask\n\tcpsid i" : "=r"(pm)::"memory");
  uint32_t ctrl = REG32 (MPU_CTRL);
  REG32 (MPU_CTRL) = 0;
  __asm__ volatile ("dsb\n\tisb" ::: "memory");

  for (uint32_t r = c->mpu_region; r <= c->mpu_region + 1u; ++r)
    {
      REG32 (MPU_RNR) = r;
      /* SH = 0, AP = 00 (privileged read/write), XN = 1. */
      REG32 (MPU_RBAR) = base | 1u;
      /* AttrIndx 0 (whatever it is: nothing is ever accessed), EN = 1. */
      REG32 (MPU_RLAR) = limit | 1u;
    }

  /* MemManage at priority 0, so it preempts everything it can. */
  ((volatile uint8_t*)SCB_SHPR1)[0] = 0;
  REG32 (SCB_SHCSR) |= 1u << 16; /* MEMFAULTENA */

  REG32 (MPU_CTRL) = ctrl | (1u << 2) | 1u; /* PRIVDEFENA, ENABLE */
  __asm__ volatile ("dsb\n\tisb\n\tmsr primask, %0" ::"r"(pm) : "memory");
  return SMMU_OK;
}
