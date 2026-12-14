/*
 * main.c - Real-application software MMU suite on a standard Raspberry Pi
 * Pico 2 (RP2350A: 520 KB SRAM, 4 MB Flash, NO PSRAM, swap = NULL).
 *
 *   virtual window  0x60000000, 8 MB (MPU regions 6 + 7)
 *   page frames     FRAMES_KB of SRAM (224 KB @ 4 KB pages, 176 KB @ 1 KB)
 *   swap            NULL (no PSRAM; Flash is never used as swap)
 *   assets          ~1.57 MB Flash pack (.asset) read via uncached XIP CS0
 *                   alias 0x14xxxxxx (single-pass read; 4 MB Pico 2 Flash
 *                   does not require verify retries)
 *
 * Runs three real no-PSRAM embedded applications:
 *   1. 1 MB Demand-Paged Flash Sprite Atlas + 3x3 Filter + CoW Dirty Retention
 *   2. Multi-Tenant Isolated Telemetry KV DB (12.1 MB Overcommit, No PSRAM)
 *   3. 48 kHz Polyphonic 512 KB Flash Synth & Unlimited Software Watchpoints
 */

#include "app.h"

#include <string.h>

#ifndef PAGE_SHIFT
#define PAGE_SHIFT 12
#endif
#ifndef FRAMES_KB
#define FRAMES_KB 224
#endif

#define FLASH_UNCACHED_DELTA 0x04000000u
#define NFRAMES              ((FRAMES_KB * 1024u) >> PAGE_SHIFT)

static uint8_t frames[NFRAMES << PAGE_SHIFT] __attribute__ ((aligned (16)));
static smmu_frame_t frame_desc[NFRAMES];
static smmu_pte_t global_pte[APP_WIN_SIZE >> PAGE_SHIFT];
static smmu_backend_t flash_be;

extern const uint8_t asset_pack[], asset_pack_end[];

unsigned g_app_checks, g_app_failures;

/* ---- fault capture / software watchpoint hook --------------------------- */

static volatile bool g_fault_skip;
static volatile uint32_t g_fault_count;
static smmu_fault_info_t g_fault_last;
static app_fault_cb_t g_fault_cb;

void
app_set_fault_capture (bool skip, app_fault_cb_t cb)
{
  g_fault_skip = skip;
  g_fault_cb = cb;
  g_fault_count = 0;
  memset (&g_fault_last, 0, sizeof g_fault_last);
}

uint32_t
app_fault_capture_count (void)
{
  return g_fault_count;
}

smmu_fault_info_t
app_fault_capture_last (void)
{
  return g_fault_last;
}

smmu_segv_action_t
smmu_segv_hook (const smmu_fault_info_t* info)
{
  if (!g_fault_skip)
    return SMMU_SEGV_PANIC;
  g_fault_count++;
  g_fault_last = *info;
  if (g_fault_cb != NULL)
    g_fault_cb (info);
  return SMMU_SEGV_SKIP;
}

/* ---- entry -------------------------------------------------------------- */

int
main (void)
{
  platform_init ();
  uint32_t mhz = app_cpu_hz () / 1000000u;
  uint32_t m0_div = (*(volatile uint32_t*)0x400D000Cu) & 0xFFu;
  uint32_t pack_size = (uint32_t)(asset_pack_end - asset_pack);

  aprintf ("\n==========================================================\n");
  aprintf ("  smmu real-application suite on Standard Pico 2 (RP2350A)\n");
  aprintf ("==========================================================\n");
  aprintf ("clk_sys %lu MHz, %u-byte pages, %u SRAM frames (%u KB), "
           "NO PSRAM (swap=NULL), Flash M0 CLKDIV %lu (~%lu MHz), "
           "pack %lu KB\n",
           (unsigned long)mhz, 1u << PAGE_SHIFT, (unsigned)NFRAMES,
           (unsigned)FRAMES_KB, (unsigned long)m0_div,
           (unsigned long)(m0_div ? mhz / m0_div : 0u),
           (unsigned long)(pack_size / 1024u));

  void* flash_uncached
      = (void*)((uintptr_t)asset_pack + FLASH_UNCACHED_DELTA);
  smmu_backend_memory_init (&flash_be, flash_uncached, pack_size,
                            SMMU_BE_READONLY | SMMU_BE_WEAR_LIMITED);

  /* Confirm Flash is strictly refused as a swap backend. */
  smmu_config_t cfg = {
    .window_base = APP_WIN_BASE,
    .window_size = APP_WIN_SIZE,
    .page_shift = PAGE_SHIFT,
    .frame_memory = frames,
    .frame_desc = frame_desc,
    .nframes = NFRAMES,
    .swap = &flash_be,
    .swap_bitmap = NULL,
    .global_pte = global_pte,
    .mpu_region = 6,
  };
  APP_CHECK_EQ (smmu_init (&cfg), SMMU_E_INVAL);

  /* Standard Pico 2 mode: swap = NULL (clean Flash pages evict freely,
   * dirty pages stay resident in SRAM). */
  cfg.swap = NULL;
  APP_CHECK_EQ (smmu_init (&cfg), SMMU_OK);
  APP_CHECK_EQ (smmu_mpu_install (), SMMU_OK);

  uint32_t frames0 = smmu_free_frames ();
  uint32_t t_all = app_cycles ();

  app_atlas (&flash_be, pack_size);
  APP_CHECK_EQ (smmu_free_frames (), frames0);

  app_telemetry_db (&flash_be, pack_size);
  APP_CHECK_EQ (smmu_free_frames (), frames0);

  app_synth_watch (&flash_be, pack_size);
  APP_CHECK_EQ (smmu_free_frames (), frames0);

  uint32_t total_ms = app_us_from_cycles (app_cycles () - t_all) / 1000u;
  smmu_stats_t st;
  smmu_get_stats (&st);
  aprintf ("\nSummary: total %lu ms, swap writes %lu, frames %lu/%lu free\n",
           (unsigned long)total_ms, (unsigned long)st.swap_outs,
           (unsigned long)smmu_free_frames (), (unsigned long)frames0);
  aprintf ("%u checks, %u failures\nRESULT: %s\n", g_app_checks,
           g_app_failures, g_app_failures ? "FAIL" : "PASS");
  app_exit (g_app_failures ? 1 : 0);
}
