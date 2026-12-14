/*
 * smmu-internal.h - state and functions shared by the smmu sources.
 * Every function with the _l suffix must be called with the lock held.
 */

#ifndef SMMU_INTERNAL_H_
#define SMMU_INTERNAL_H_

#include <smmu/smmu-port.h>
#include <smmu/smmu.h>

#include <stdbool.h>

typedef struct smmu_excl
{
  uint32_t va;  /* reserved granule (8-byte aligned) */
  uint8_t valid;
} smmu_excl_t;

/* One-entry translation cache per core. Read and written only under the
 * lock, and flushed for every core under the lock, so it never needs a
 * cross-core shootdown. */
typedef struct smmu_tlb
{
  smmu_space_t* space; /* the current space it was filled for */
  smmu_pte_t* pte;
  uint8_t* base; /* frame address */
  uint32_t vpn;
  uint8_t prot;
  uint8_t valid;
} smmu_tlb_t;

typedef struct smmu_state
{
  smmu_config_t cfg;
  uint32_t npages;
  uint32_t psize;
  uint32_t pmask;
  uint32_t nslots;
  uint32_t swap_hand;
  uint32_t hand;
  uint32_t free_frames;
  smmu_space_t global;
  smmu_space_t* active[SMMU_MAX_CPUS];
  smmu_stats_t st;
  smmu_excl_t excl[SMMU_MAX_CPUS];
  smmu_tlb_t tlb[SMMU_MAX_CPUS];
  bool ready;
} smmu_state_t;

extern smmu_state_t smmu_g;

static inline void
smmu_tlb_flush_l (void)
{
  for (unsigned c = 0; c < SMMU_MAX_CPUS; ++c)
    smmu_g.tlb[c].valid = 0;
}

static inline bool
smmu_in_window (uint32_t va)
{
  return (va - smmu_g.cfg.window_base) < smmu_g.cfg.window_size;
}

/* Find the physical byte that backs va, bringing the page in if needed and
 * checking the permission. sp_hint NULL = the current space of this core.
 * Returns SMMU_OK, SMMU_E_FAULT, SMMU_E_ACCESS, SMMU_E_NOMEM or SMMU_E_IO.
 * The pointer is valid up to the end of the page, until the lock is
 * released. */
int smmu_touch_l (smmu_space_t* sp_hint, uint32_t va, bool write,
                  uint8_t** out);

/* Emulated access of 1, 2 or 4 bytes (any alignment, may cross pages). */
int smmu_access_l (uint32_t va, unsigned size, bool write, uint32_t* val);

/* Exclusive monitor emulation. */
void smmu_excl_set_l (unsigned cpu, uint32_t va);
bool smmu_excl_check_l (unsigned cpu, uint32_t va);
void smmu_excl_clear_l (unsigned cpu);

/* The emulator: decode and perform the instruction at the stacked PC.
 * Returns 0, or a smmu_fault_reason_t when the fault must be reported. */
int smmu_emulate_l (smmu_exc_t* x, uint32_t* frame, uint32_t sp_value,
                    bool fp_ext, smmu_fault_info_t* info);

#endif /* SMMU_INTERNAL_H_ */
