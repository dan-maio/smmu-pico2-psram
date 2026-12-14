/*
 * main.c - the smmu tests on the Pi-Zero RP2350B (16 MB flash, 8 MB PSRAM).
 *
 *   window    0x60000000, 8 MB (16 KB of page table at 4 KB pages)
 *   frames    FRAMES_KB of the 520 KB SRAM (default 192 KB)
 *   swap      the 8 MB PSRAM, through its uncached alias 0x15000000
 *   assets    the pack in flash (.asset), read through a verifying
 *             read-only flash backend (the 16 MB flash is marginal in XIP)
 */

#include "test.h"

#include <smmu/smmu.h>

#include <stdbool.h>

#ifndef PAGE_SHIFT
#define PAGE_SHIFT 12
#endif
#ifndef FRAMES_KB
#define FRAMES_KB 192
#endif
#ifndef BIGDATA_KB
#define BIGDATA_KB 1024
#endif

#define WINDOW_BASE 0x60000000u
#define WINDOW_SIZE (8u << 20)
#define FLASH_UNCACHED_DELTA 0x04000000u /* 0x10xxxxxx -> 0x14xxxxxx */
#define PSRAM_UNCACHED 0x15000000u
#define SWAP_SIZE (8u << 20)

#define NFRAMES ((FRAMES_KB * 1024u) >> PAGE_SHIFT)
#define NSLOTS (SWAP_SIZE >> PAGE_SHIFT)

static uint8_t frames[NFRAMES << PAGE_SHIFT] __attribute__ ((aligned (16)));
static smmu_frame_t frame_desc[NFRAMES];
static uint32_t swap_bitmap[(NSLOTS + 31) / 32];
static smmu_pte_t global_pte[WINDOW_SIZE >> PAGE_SHIFT];
static smmu_backend_t swap, flash;

extern const uint8_t asset_pack[], asset_pack_end[];
bool platform_init (void);
extern int g_strex_traps;

int
main (void)
{
  bool psram_ok = platform_init ();
  uint32_t m1_timing = *(volatile uint32_t*)0x400D0020u;
  uint32_t m1_div = m1_timing & 0xFFu;
  uint32_t mhz = tcpu_hz () / 1000000u;
  tprintf ("\nsmmu tests on the Pi-Zero RP2350B at %lu MHz: %u-byte pages, "
           "%u frames (%u KB), PSRAM %s (CLKDIV %lu, SCK ~%lu MHz)\n",
           (unsigned long)mhz, 1u << PAGE_SHIFT, (unsigned)NFRAMES,
           (unsigned)FRAMES_KB, psram_ok ? "ok" : "NOT FOUND",
           (unsigned long)m1_div,
           (unsigned long)(m1_div ? mhz / m1_div : 0u));
  if (!psram_ok)
    {
      tprintf ("RESULT: FAIL\n");
      test_exit (1);
    }

  smmu_backend_memory_init (&swap, (void*)PSRAM_UNCACHED, SWAP_SIZE, 0);
  uint32_t pack_size = (uint32_t)(asset_pack_end - asset_pack);
  /* Use the uncached XIP CS0 alias so SMMU_BE_VERIFY performs two independent
   * flash reads rather than hitting the 16 KB XIP cache on the second pass. */
  void* flash_uncached
      = (void*)((uintptr_t)asset_pack + FLASH_UNCACHED_DELTA);
  smmu_backend_memory_init (&flash, flash_uncached, pack_size,
                            SMMU_BE_READONLY | SMMU_BE_WEAR_LIMITED
                                | SMMU_BE_VERIFY);

  smmu_config_t cfg = {
    .window_base = WINDOW_BASE,
    .window_size = WINDOW_SIZE,
    .page_shift = PAGE_SHIFT,
    .frame_memory = frames,
    .frame_desc = frame_desc,
    .nframes = NFRAMES,
    .swap = &flash,
    .swap_bitmap = swap_bitmap,
    .global_pte = global_pte,
    .mpu_region = 6,
  };
  CHECK_EQ (smmu_init (&cfg), SMMU_E_INVAL); /* flash is never swap */
  cfg.swap = &swap;
  CHECK_EQ (smmu_init (&cfg), SMMU_OK);
  CHECK_EQ (smmu_mpu_install (), SMMU_OK);

  test_insn (WINDOW_BASE + 0x000000u);
  test_api (WINDOW_BASE + 0x010000u);
  scenario_assets (WINDOW_BASE + 0x100000u, WINDOW_BASE + 0x300000u,
                   asset_pack, pack_size, &flash);
  scenario_bigdata (WINDOW_BASE + 0x400000u, BIGDATA_KB * 1024u);

  smmu_stats_t st;
  smmu_get_stats (&st);
  tprintf ("\nflash verify retries: %lu; STREX to the window %s\n",
           (unsigned long)st.verify_retries,
           g_strex_traps ? "traps (exclusives emulated)"
                         : "does NOT trap (no exclusives in the window)");
  tprintf ("%u checks, %u failures\nRESULT: %s\n", g_checks, g_failures,
           g_failures ? "FAIL" : "PASS");
  test_exit (g_failures ? 1 : 0);
}
