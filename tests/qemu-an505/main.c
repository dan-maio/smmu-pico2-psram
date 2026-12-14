/*
 * main.c - the smmu test program for QEMU mps2-an505 (one Cortex-M33).
 *
 *   window    0x60000000, 16 MB
 *   frames    FRAMES_KB of SSRAM1 (default 128 KB): a small "SRAM"
 *   swap      8 MB of the board's PSRAM at 0x80000000 (as on the RP2350)
 *   assets    the pack is linked into the image (on hardware it is flash)
 */

#include "test.h"

#include <smmu/smmu.h>

#ifndef PAGE_SHIFT
#define PAGE_SHIFT 12
#endif
#ifndef FRAMES_KB
#define FRAMES_KB 128
#endif

#define WINDOW_BASE 0x60000000u
#define WINDOW_SIZE (16u << 20)
#define PSRAM_BASE 0x80000000u
#define SWAP_SIZE (8u << 20)

#define NFRAMES ((FRAMES_KB * 1024u) >> PAGE_SHIFT)
#define NSLOTS (SWAP_SIZE >> PAGE_SHIFT)

static uint8_t frames[NFRAMES << PAGE_SHIFT] __attribute__ ((aligned (16)));
static smmu_frame_t frame_desc[NFRAMES];
static uint32_t swap_bitmap[(NSLOTS + 31) / 32];
static smmu_pte_t global_pte[WINDOW_SIZE >> PAGE_SHIFT];
static smmu_backend_t swap;

extern const uint8_t asset_pack[], asset_pack_end[];

uint32_t
tcycles (void)
{
  return 0;
}

uint32_t
tcpu_hz (void)
{
  return 0;
}

int
main (void)
{
  tprintf ("smmu tests on QEMU mps2-an505: %u-byte pages, %u frames "
           "(%u KB), swap %u MB\n",
           1u << PAGE_SHIFT, (unsigned)NFRAMES, (unsigned)FRAMES_KB,
           (unsigned)(SWAP_SIZE >> 20));

  smmu_backend_memory_init (&swap, (void*)PSRAM_BASE, SWAP_SIZE, 0);
  smmu_config_t cfg = {
    .window_base = WINDOW_BASE,
    .window_size = WINDOW_SIZE,
    .page_shift = PAGE_SHIFT,
    .frame_memory = frames,
    .frame_desc = frame_desc,
    .nframes = NFRAMES,
    .swap = &swap,
    .swap_bitmap = swap_bitmap,
    .global_pte = global_pte,
    .mpu_region = 6,
  };
  CHECK_EQ (smmu_init (&cfg), SMMU_OK);
  CHECK_EQ (smmu_mpu_install (), SMMU_OK);

  /* Flash is never accepted as swap. */
  smmu_backend_t flash;
  smmu_backend_memory_init (&flash, (void*)asset_pack, 1u << 20,
                            SMMU_BE_WEAR_LIMITED | SMMU_BE_READONLY);
  cfg.swap = &flash;
  CHECK_EQ (smmu_init (&cfg), SMMU_E_INVAL);
  cfg.swap = &swap;
  CHECK_EQ (smmu_init (&cfg), SMMU_OK);

  test_insn (WINDOW_BASE + 0x000000u);
  test_api (WINDOW_BASE + 0x010000u);
  scenario_assets (WINDOW_BASE + 0x100000u, WINDOW_BASE + 0x300000u,
                   asset_pack, (uint32_t)(asset_pack_end - asset_pack), NULL);
  scenario_bigdata (WINDOW_BASE + 0x400000u, 4u << 20);

  tprintf ("\n%u checks, %u failures\nRESULT: %s\n", g_checks, g_failures,
           g_failures ? "FAIL" : "PASS");
  return g_failures ? 1 : 0;
}
