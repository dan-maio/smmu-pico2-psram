/*
 * main.c - RP2350-PiZero real-application software MMU showcase.
 *
 * Hardware layout (Pi-Zero RP2350B: 520 KB SRAM, 16 MB flash, 8 MB PSRAM):
 *   virtual window  0x60000000, 8 MB
 *   page frames     FRAMES_KB of SRAM (192 KB @ 4 KB pages, 160 KB @ 1 KB)
 *   swap            8 MB PSRAM via uncached alias 0x15000000
 *   assets          ~836 KB flash pack (.asset) via uncached alias 0x14xxxxxx
 *                   with read-twice SMMU_BE_VERIFY
 *
 * Runs three real embedded applications:
 *   1. 4 MB RGB565 Tile Compositor & 3x3 Image Filter (Tier B + Tier C + CoW)
 *   2. Multi-Tenant Isolated Telemetry KV Database (2 private spaces + guard)
 *   3. 48 kHz Polyphonic Wavetable Synth & Software Watchpoint Debugger
 */

#include "app.h"

#include <string.h>

#ifndef PAGE_SHIFT
#define PAGE_SHIFT 12
#endif
#ifndef FRAMES_KB
#define FRAMES_KB 192
#endif

#define FLASH_UNCACHED_DELTA 0x04000000u
#define PSRAM_UNCACHED       0x15000000u
#define SWAP_SIZE            (8u << 20)

#define NFRAMES ((FRAMES_KB * 1024u) >> PAGE_SHIFT)
#define NSLOTS  (SWAP_SIZE >> PAGE_SHIFT)

static uint8_t frames[NFRAMES << PAGE_SHIFT] __attribute__ ((aligned (16)));
static smmu_frame_t frame_desc[NFRAMES];
static uint32_t swap_bitmap[(NSLOTS + 31u) / 32u];
static smmu_pte_t global_pte[APP_WIN_SIZE >> PAGE_SHIFT];
static smmu_backend_t swap_be, flash_be;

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
  bool psram_ok = platform_init ();
  uint32_t m1_div = (*(volatile uint32_t*)0x400D0020u) & 0xFFu;
  uint32_t mhz = app_cpu_hz () / 1000000u;

  aprintf ("\n==========================================================\n");
  aprintf ("  smmu real-application suite on Pi-Zero RP2350B\n");
  aprintf ("==========================================================\n");
  aprintf ("clk_sys %lu MHz, %u-byte pages, %u SRAM frames (%u KB), "
           "PSRAM %s (CLKDIV %lu, SCK ~%lu MHz)\n",
           (unsigned long)mhz, 1u << PAGE_SHIFT, (unsigned)NFRAMES,
           (unsigned)FRAMES_KB, psram_ok ? "ok" : "NOT FOUND",
           (unsigned long)m1_div,
           (unsigned long)(m1_div ? mhz / m1_div : 0u));
  if (!psram_ok)
    {
      aprintf ("RESULT: FAIL\n");
      app_exit (1);
    }

  smmu_backend_memory_init (&swap_be, (void*)PSRAM_UNCACHED, SWAP_SIZE, 0);
  uint32_t pack_size = (uint32_t)(asset_pack_end - asset_pack);
  void* flash_uncached
      = (void*)((uintptr_t)asset_pack + FLASH_UNCACHED_DELTA);
  smmu_backend_memory_init (&flash_be, flash_uncached, pack_size,
                            SMMU_BE_READONLY | SMMU_BE_WEAR_LIMITED
                                | SMMU_BE_VERIFY);

  smmu_config_t cfg = {
    .window_base = APP_WIN_BASE,
    .window_size = APP_WIN_SIZE,
    .page_shift = PAGE_SHIFT,
    .frame_memory = frames,
    .frame_desc = frame_desc,
    .nframes = NFRAMES,
    .swap = &swap_be,
    .swap_bitmap = swap_bitmap,
    .global_pte = global_pte,
    .mpu_region = 6,
  };
  APP_CHECK_EQ (smmu_init (&cfg), SMMU_OK);
  APP_CHECK_EQ (smmu_mpu_install (), SMMU_OK);

  uint32_t frames0 = smmu_free_frames ();
  uint32_t slots0 = smmu_free_slots ();
  uint32_t t_all = app_cycles ();

  app_compositor (&flash_be, pack_size);
  APP_CHECK_EQ (smmu_free_frames (), frames0);
  APP_CHECK_EQ (smmu_free_slots (), slots0);

  app_telemetry_db (&flash_be, pack_size);
  APP_CHECK_EQ (smmu_free_frames (), frames0);
  APP_CHECK_EQ (smmu_free_slots (), slots0);

  app_synth_watch (&flash_be, pack_size);
  APP_CHECK_EQ (smmu_free_frames (), frames0);
  APP_CHECK_EQ (smmu_free_slots (), slots0);

  uint32_t total_ms = app_us_from_cycles (app_cycles () - t_all) / 1000u;
  smmu_stats_t st;
  smmu_get_stats (&st);
  aprintf ("\nSummary: total %lu ms, flash verify retries %lu, "
           "frames %lu/%lu free, swap %lu/%lu free\n",
           (unsigned long)total_ms, (unsigned long)st.verify_retries,
           (unsigned long)smmu_free_frames (), (unsigned long)frames0,
           (unsigned long)smmu_free_slots (), (unsigned long)slots0);
  aprintf ("%u checks, %u failures\nRESULT: %s\n", g_app_checks,
           g_app_failures, g_app_failures ? "FAIL" : "PASS");
  app_exit (g_app_failures ? 1 : 0);
}
