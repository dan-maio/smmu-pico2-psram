/*
 * test-api.c - the kernel-side API: map/unmap/protect, pin, segv, spaces,
 * backend mappings and sync, swap accounting.
 */

#include "test.h"

#include <smmu/smmu.h>

#include <string.h>

volatile int g_segv_skip;
volatile unsigned g_segv_count;
smmu_fault_info_t g_segv_last;

smmu_segv_action_t
smmu_segv_hook (const smmu_fault_info_t* info)
{
  if (!g_segv_skip)
    return SMMU_SEGV_PANIC;
  g_segv_count++;
  g_segv_last = *info;
  return SMMU_SEGV_SKIP;
}

static uint8_t shared_store[8192] __attribute__ ((aligned (16)));

void
test_api (uint32_t W)
{
  tprintf ("\n[api] mappings, protection, pinning, spaces, backends\n");
  smmu_space_t* g = smmu_global_space ();
  uint32_t P = 1u << 12; /* tests use 4 KB steps: valid for 1 KB pages too */
  uint32_t f0 = smmu_free_frames ();

  /* Argument checks. */
  CHECK_EQ (smmu_map (g, W + 1, P, SMMU_PROT_RW, SMMU_MAP_ANON, 0, 0, 0),
            SMMU_E_INVAL);
  CHECK_EQ (smmu_map (g, W, 0, SMMU_PROT_RW, SMMU_MAP_ANON, 0, 0, 0),
            SMMU_E_INVAL);
  CHECK_EQ (smmu_map (g, 0x20000000u, P, SMMU_PROT_RW, SMMU_MAP_ANON, 0, 0,
                      0),
            SMMU_E_INVAL);
  CHECK_EQ (smmu_map (g, W, P, SMMU_PROT_RW, SMMU_MAP_COPY, 0, 0, 0),
            SMMU_E_INVAL);

  /* Overlap. */
  CHECK_EQ (smmu_map (g, W, 4 * P, SMMU_PROT_RW, SMMU_MAP_ANON, 0, 0, 0),
            SMMU_OK);
  CHECK_EQ (smmu_map (g, W + 3 * P, 2 * P, SMMU_PROT_RW, SMMU_MAP_ANON, 0, 0,
                      0),
            SMMU_E_EXIST);

  /* Read-only: a store is a protection fault; skipped, it changes nothing. */
  volatile uint32_t* p = (volatile uint32_t*)W;
  p[0] = 0x1234;
  CHECK_EQ (smmu_protect (g, W, P, SMMU_PROT_READ), SMMU_OK);
  g_segv_skip = 1;
  g_segv_count = 0;
  p[0] = 0x5678;
  CHECK_EQ (g_segv_count, 1);
  CHECK_EQ (g_segv_last.reason, SMMU_FAULT_PROT);
  CHECK_EQ (g_segv_last.va, W);
  CHECK_EQ (g_segv_last.write, 1);
  CHECK_EQ (p[0], 0x1234);
  /* The neighbour page (split off by protect) is still writable. */
  p[P / 4] = 7;
  CHECK_EQ (p[P / 4], 7);
  CHECK_EQ (g_segv_count, 1);

  /* No access at all: loads read zero when skipped. */
  CHECK_EQ (smmu_protect (g, W, P, SMMU_PROT_NONE), SMMU_OK);
  CHECK_EQ (p[0], 0);
  CHECK_EQ (g_segv_count, 2);
  CHECK_EQ (g_segv_last.reason, SMMU_FAULT_PROT);
  CHECK_EQ (smmu_protect (g, W, P, SMMU_PROT_RW), SMMU_OK);
  CHECK_EQ (p[0], 0x1234);

  /* An unmapped address. */
  CHECK_EQ (*(volatile uint32_t*)(W + 8 * P), 0);
  CHECK_EQ (g_segv_count, 3);
  CHECK_EQ (g_segv_last.reason, SMMU_FAULT_UNMAPPED);
  g_segv_skip = 0;

  /* Pinning: a direct pointer, the same bytes. */
  uint32_t* direct = (uint32_t*)smmu_pin (g, W + P + 16, 1);
  CHECK (direct != NULL);
  if (direct != NULL)
    {
      CHECK (!((uint32_t)direct >= W && (uint32_t)direct < W + 4 * P));
      direct[0] = 0xD1EC7u;
      CHECK_EQ (p[(P + 16) / 4], 0xD1EC7u);
      /* A pinned page blocks unmap. */
      CHECK_EQ (smmu_unmap (g, W, 4 * P), SMMU_E_BUSY);
      smmu_unpin (g, W + P + 16);
    }

  /* Partial unmap, then the hole faults. */
  CHECK_EQ (smmu_unmap (g, W + P, P), SMMU_OK);
  g_segv_skip = 1;
  (void)*(volatile uint32_t*)(W + P);
  CHECK_EQ (g_segv_count, 4);
  g_segv_skip = 0;
  CHECK_EQ (p[0], 0x1234);
  CHECK_EQ (smmu_unmap (g, W, P), SMMU_OK);
  CHECK_EQ (smmu_unmap (g, W + 2 * P, 2 * P), SMMU_OK);
  CHECK_EQ (smmu_free_frames (), f0);

  /* A private space shadows the global one at the same address. */
  static smmu_space_t sp;
  static smmu_pte_t* pte;
#ifndef TEST_SPACE_PTES
#define TEST_SPACE_PTES 16384 /* 16 MB of 1 KB pages */
#endif
  static smmu_pte_t pte_store[TEST_SPACE_PTES];
  pte = pte_store;
  CHECK (smmu_space_entries () <= sizeof pte_store / sizeof pte_store[0]);
  CHECK_EQ (smmu_space_init (&sp, pte, "private"), SMMU_OK);
  CHECK_EQ (smmu_map (g, W, P, SMMU_PROT_RW, SMMU_MAP_ANON, 0, 0, 0),
            SMMU_OK);
  CHECK_EQ (smmu_map (&sp, W, P, SMMU_PROT_RW, SMMU_MAP_ANON, 0, 0, 0),
            SMMU_OK);
  p[0] = 111; /* global */
  smmu_activate (&sp);
  CHECK_EQ (p[0], 0);
  p[0] = 222; /* private */
  smmu_activate (NULL);
  CHECK_EQ (p[0], 111);
  uint32_t v = 0;
  smmu_read (&sp, W, &v, 4);
  CHECK_EQ (v, 222);
  smmu_space_destroy (&sp);
  CHECK_EQ (smmu_unmap (g, W, P), SMMU_OK);
  CHECK_EQ (smmu_free_frames (), f0);

  /* A shared backend mapping: writes reach the store on sync. */
  smmu_backend_t be;
  for (unsigned i = 0; i < sizeof shared_store; ++i)
    shared_store[i] = (uint8_t)i;
  smmu_backend_memory_init (&be, shared_store, sizeof shared_store, 0);
  CHECK_EQ (smmu_map (g, W, 2 * P, SMMU_PROT_RW, SMMU_MAP_BACKEND, 0, &be, 0),
            SMMU_OK);
  CHECK_EQ (*(volatile uint8_t*)(W + 300), (uint8_t)300);
  *(volatile uint32_t*)(W + P) = 0xFEEDFACEu;
  CHECK (memcmp (&shared_store[P], "\xCE\xFA\xED\xFE", 4) != 0);
  CHECK_EQ (smmu_sync (g, W, 2 * P), SMMU_OK);
  CHECK (memcmp (&shared_store[P], "\xCE\xFA\xED\xFE", 4) == 0);
  *(volatile uint32_t*)(W + 4) = 0xABCDu;
  CHECK_EQ (smmu_unmap (g, W, 2 * P), SMMU_OK); /* writes back as well */
  CHECK_EQ (shared_store[4], 0xCD);

  /* Flash is refused as swap; a wear-limited backend cannot be mapped for
   * shared write-back. */
  smmu_backend_t flash;
  smmu_backend_memory_init (&flash, shared_store, sizeof shared_store,
                            SMMU_BE_WEAR_LIMITED | SMMU_BE_READONLY);
  CHECK_EQ (smmu_map (g, W, P, SMMU_PROT_RW, SMMU_MAP_BACKEND, 0, &flash, 0),
            SMMU_E_INVAL);
  CHECK_EQ (smmu_map (g, W, P, SMMU_PROT_RW, SMMU_MAP_COPY, 0, &flash, 0),
            SMMU_OK);
  CHECK_EQ (*(volatile uint8_t*)(W + 9), 9);
  *(volatile uint8_t*)(W + 9) = 0x99; /* copy on write: private */
  CHECK_EQ (*(volatile uint8_t*)(W + 9), 0x99);
  CHECK_EQ (shared_store[9], 9);
  CHECK_EQ (smmu_unmap (g, W, P), SMMU_OK);
  CHECK_EQ (smmu_free_frames (), f0);
}
