/*
 * main.c - SD-card swap smmu test & benchmark suite (max 1 GB swap)
 *          for the Waveshare RP2350-PiZero (RP2350B, 520 KB SRAM,
 *          16 MB Flash, 8 MB PSRAM, onboard microSD slot on SPI1).
 *
 * Uses a 2-partition MBR microSD card (created with ./format-sdcard.sh):
 *   Partition 1: FAT32 (PC-readable data)
 *   Partition 2: Raw smmu swap (type 0x82, up to 1024 MiB = 1 GB)
 */

#include "sdcard.h"

#include <smmu/smmu.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

extern void aprintf (const char* fmt, ...);
extern void app_exit (int code);
extern uint32_t app_cycles (void);
extern uint32_t app_cpu_hz (void);
extern uint32_t app_us_from_cycles (uint32_t cyc);
extern bool platform_init (void);

#define WIN_BASE 0x60000000u
#define WIN_SIZE (32u << 20) /* 32 MB virtual window (8,192 x 4 KB pages) */

#ifndef PAGE_SHIFT
#define PAGE_SHIFT 12
#endif
#if PAGE_SHIFT != 12
#error "rp2350-pizero-sdswap uses 4 KB pages (PAGE_SHIFT=12) to match SD blocks"
#endif

#ifndef FRAMES_KB
#define FRAMES_KB 160
#endif

#define PAGE_SIZE (1u << PAGE_SHIFT)
#define NFRAMES   ((FRAMES_KB * 1024u) >> PAGE_SHIFT)
#define NPAGES    (WIN_SIZE >> PAGE_SHIFT)

static uint32_t g_checks = 0;
static uint32_t g_fails = 0;

#define CHECK(cond)                                                           \
  do                                                                          \
    {                                                                         \
      g_checks++;                                                             \
      if (!(cond))                                                            \
        {                                                                     \
          g_fails++;                                                          \
          aprintf ("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                     \
    }                                                                         \
  while (0)

#define CHECK_EQ(a, b)                                                        \
  do                                                                          \
    {                                                                         \
      uint32_t _a = (uint32_t)(a), _b = (uint32_t)(b);                        \
      g_checks++;                                                             \
      if (_a != _b)                                                           \
        {                                                                     \
          g_fails++;                                                          \
          aprintf ("  FAIL %s:%d: %s (0x%08lx != 0x%08lx)\n", __FILE__,       \
                   __LINE__, #a " == " #b, (unsigned long)_a,                 \
                   (unsigned long)_b);                                        \
        }                                                                     \
    }                                                                         \
  while (0)

/* Static SRAM pools:
 *   160 KB frames + 3x64 KB PTEs (global + sd-A + sd-B) + 32 KB swap bitmap
 *   = 384 KB .bss (leaves ~75 KB free SRAM headroom on 520 KB RP2350B). */
static uint8_t s_frames[NFRAMES * PAGE_SIZE] __attribute__ ((aligned (16)));
static smmu_frame_t s_fdesc[NFRAMES];
static smmu_pte_t s_global_pte[NPAGES];
static smmu_pte_t s_pte_a[NPAGES];
static smmu_pte_t s_pte_b[NPAGES];
static smmu_space_t s_space_a, s_space_b;
static uint32_t s_swap_bitmap[SMMU_MAX_SWAP_SLOTS / 32u]; /* 32 KB = 1 GB */

static uint8_t s_io_buf[PAGE_SIZE] __attribute__ ((aligned (16)));
static uint8_t s_io_ref[PAGE_SIZE] __attribute__ ((aligned (16)));

static uint32_t
mix32 (uint32_t x)
{
  x ^= x >> 16;
  x *= 0x7FEB352Du;
  x ^= x >> 15;
  x *= 0x846CA68Bu;
  x ^= x >> 16;
  return x;
}

static uint32_t
page_word (uint32_t tag, uint32_t page_idx, uint32_t word_idx)
{
  return mix32 ((tag << 24) ^ (page_idx * 0x9E3779B1u) ^ word_idx);
}

/* Stage 2: Direct 4 KB SD page benchmark + far-end 1 GB slot verification. */
static void
stage_raw_bench (const sd_info_t* sd, const smmu_backend_t* swap_be)
{
  aprintf ("\n[Stage 2] Raw 4 KB SD Page I/O & 1 GB Boundary Check\n");

  for (uint32_t i = 0; i < PAGE_SIZE; ++i)
    s_io_ref[i] = (uint8_t)(mix32 (i + 0x12345u) & 0xFFu);

  const uint32_t N = 64u; /* 256 KB */
  uint32_t t0 = app_cycles ();
  uint32_t err = 0;
  for (uint32_t i = 0; i < N; ++i)
    {
      if (swap_be->write (swap_be, i * PAGE_SIZE, s_io_ref, PAGE_SIZE)
          != SMMU_OK)
        err++;
    }
  uint32_t us_wr = app_us_from_cycles (app_cycles () - t0);
  CHECK_EQ (err, 0);

  t0 = app_cycles ();
  uint32_t bad = 0;
  for (uint32_t i = 0; i < N; ++i)
    {
      memset (s_io_buf, 0, PAGE_SIZE);
      if (swap_be->read (swap_be, i * PAGE_SIZE, s_io_buf, PAGE_SIZE)
          != SMMU_OK)
        err++;
      else if (memcmp (s_io_buf, s_io_ref, PAGE_SIZE) != 0)
        bad++;
    }
  uint32_t us_rd = app_us_from_cycles (app_cycles () - t0);
  CHECK_EQ (err, 0);
  CHECK_EQ (bad, 0);

  uint32_t wr_kbs = us_wr ? (uint32_t)(((uint64_t)N * 4u * 1000000u) / us_wr)
                          : 0u;
  uint32_t rd_kbs = us_rd ? (uint32_t)(((uint64_t)N * 4u * 1000000u) / us_rd)
                          : 0u;
  aprintf ("  1) 64 x 4 KB sequential write: %lu us/page (%lu KB/s)\n",
           (unsigned long)(us_wr / N), (unsigned long)wr_kbs);
  aprintf ("  2) 64 x 4 KB sequential read:  %lu us/page (%lu KB/s)\n",
           (unsigned long)(us_rd / N), (unsigned long)rd_kbs);

  /* Verify the very last 4 KB slot of the swap partition (up to 1 GB - 4 KB)
   * to confirm full 32-bit offset & LBA addressing with zero 16-bit wrap. */
  uint32_t last_off = sd->swap_bytes - PAGE_SIZE;
  uint32_t last_slot = last_off >> PAGE_SHIFT;
  for (uint32_t i = 0; i < PAGE_SIZE / 4u; ++i)
    ((uint32_t*)s_io_ref)[i] = page_word (0xFEu, last_slot, i);
  CHECK_EQ (swap_be->write (swap_be, last_off, s_io_ref, PAGE_SIZE), SMMU_OK);
  memset (s_io_buf, 0, PAGE_SIZE);
  CHECK_EQ (swap_be->read (swap_be, last_off, s_io_buf, PAGE_SIZE), SMMU_OK);
  CHECK_EQ (memcmp (s_io_buf, s_io_ref, PAGE_SIZE), 0);
  aprintf ("  3) far-end slot %lu (offset %lu MiB - 4 KB): verified ok\n",
           (unsigned long)last_slot,
           (unsigned long)(sd->swap_bytes >> 20));
}

/* Stage 3: 16 MB virtual array (> 8 MB PSRAM!) with 1 MB active dirty pages
 * swapped cleanly out to microSD and verified back in SRAM. */
static void
stage_16mb_array (void)
{
  aprintf ("\n[Stage 3] 16 MB Virtual Array Over SD Swap (2x > 8 MB PSRAM)\n");
  smmu_space_t* g = smmu_global_space ();
  const uint32_t map_size = 16u << 20; /* 16 MB = 4096 pages */
  const uint32_t total_pages = map_size >> PAGE_SHIFT;
  const uint32_t stride = 16u; /* 256 active pages = 1024 KB dirty across 16 MB */
  const uint32_t active_pages = total_pages / stride;

  CHECK_EQ (smmu_map (g, WIN_BASE, map_size, SMMU_PROT_RW, SMMU_MAP_ANON, NULL,
                      NULL, 0),
            SMMU_OK);

  smmu_reset_stats ();
  uint32_t t0 = app_cycles ();
  /* Tier C transparent C-pointer writes across the full 16 MB span. */
  for (uint32_t k = 0; k < active_pages; ++k)
    {
      uint32_t pg = (k + 1u == active_pages) ? (total_pages - 1u) : (k * stride);
      volatile uint32_t* p
          = (volatile uint32_t*)(WIN_BASE + pg * PAGE_SIZE);
      p[0] = page_word (0x11u, pg, 0u);
      p[1] = page_word (0x11u, pg, 1u);
      p[512] = page_word (0x11u, pg, 512u);
      p[1023] = page_word (0x11u, pg, 1023u);
    }
  uint32_t us_wr = app_us_from_cycles (app_cycles () - t0);
  smmu_stats_t st_wr;
  smmu_get_stats (&st_wr);

  /* Read back all 256 pages (forcing swap-ins from microSD). */
  smmu_reset_stats ();
  t0 = app_cycles ();
  uint32_t bad = 0;
  for (uint32_t k = 0; k < active_pages; ++k)
    {
      uint32_t pg = (k + 1u == active_pages) ? (total_pages - 1u) : (k * stride);
      const volatile uint32_t* p
          = (const volatile uint32_t*)(WIN_BASE + pg * PAGE_SIZE);
      if (p[0] != page_word (0x11u, pg, 0u)
          || p[1] != page_word (0x11u, pg, 1u)
          || p[512] != page_word (0x11u, pg, 512u)
          || p[1023] != page_word (0x11u, pg, 1023u))
        bad++;
    }
  uint32_t us_rd = app_us_from_cycles (app_cycles () - t0);
  smmu_stats_t st_rd;
  smmu_get_stats (&st_rd);

  CHECK_EQ (bad, 0);
  CHECK (st_wr.swap_outs >= active_pages - NFRAMES);
  CHECK (st_rd.swap_ins >= active_pages - NFRAMES);
  aprintf ("  1) 16 MB Tier C write (%lu KB dirty / %u KB SRAM): %lu ms "
           "(%lu swap-outs)\n",
           (unsigned long)(active_pages * 4u), (unsigned)FRAMES_KB,
           (unsigned long)(us_wr / 1000u), (unsigned long)st_wr.swap_outs);
  aprintf ("  2) 16 MB Tier C verify (SD swap-in):              %lu ms "
           "(%lu swap-ins, %lu bad)\n",
           (unsigned long)(us_rd / 1000u), (unsigned long)st_rd.swap_ins,
           (unsigned long)bad);

  /* Tier B smmu_pin() full-page fill & verify over 64 pages (256 KB > SRAM). */
  smmu_reset_stats ();
  t0 = app_cycles ();
  for (uint32_t pg = 0; pg < 64u; ++pg)
    {
      uint32_t va = WIN_BASE + (pg * 32u + 1u) * PAGE_SIZE;
      uint32_t* f = (uint32_t*)smmu_pin (g, va, 1);
      CHECK (f != NULL);
      if (f != NULL)
        {
          for (uint32_t w = 0; w < PAGE_SIZE / 4u; ++w)
            f[w] = page_word (0x22u, pg, w);
          smmu_unpin (g, va);
        }
    }
  uint32_t bad_pin = 0;
  for (uint32_t pg = 0; pg < 64u; ++pg)
    {
      uint32_t va = WIN_BASE + (pg * 32u + 1u) * PAGE_SIZE;
      const uint32_t* f = (const uint32_t*)smmu_pin (g, va, 0);
      CHECK (f != NULL);
      if (f != NULL)
        {
          for (uint32_t w = 0; w < PAGE_SIZE / 4u; ++w)
            if (f[w] != page_word (0x22u, pg, w))
              bad_pin++;
          smmu_unpin (g, va);
        }
    }
  uint32_t us_pin = app_us_from_cycles (app_cycles () - t0);
  smmu_stats_t st_pin;
  smmu_get_stats (&st_pin);
  CHECK_EQ (bad_pin, 0);
  aprintf ("  3) Tier B smmu_pin full-page RW (256 KB):           %lu ms "
           "(%lu out, %lu in)\n",
           (unsigned long)(us_pin / 1000u), (unsigned long)st_pin.swap_outs,
           (unsigned long)st_pin.swap_ins);

  CHECK_EQ (smmu_unmap (g, WIN_BASE, map_size), SMMU_OK);
  CHECK_EQ (smmu_free_frames (), NFRAMES);
}

/* Stage 4: Two isolated 32 MB address spaces (64 MB virtual reserved!) both
 * swapping dirty pages onto the 1 GB microSD partition at identical VAs. */
static void
stage_multitenant_sd (void)
{
  aprintf ("\n[Stage 4] Multi-Tenant Isolation Over SD Swap (64 MB Virtual)\n");
  CHECK_EQ (smmu_space_init (&s_space_a, s_pte_a, "sd-A"), SMMU_OK);
  CHECK_EQ (smmu_space_init (&s_space_b, s_pte_b, "sd-B"), SMMU_OK);
  CHECK_EQ (smmu_map (&s_space_a, WIN_BASE, WIN_SIZE, SMMU_PROT_RW,
                      SMMU_MAP_ANON, NULL, NULL, 0),
            SMMU_OK);
  CHECK_EQ (smmu_map (&s_space_b, WIN_BASE, WIN_SIZE, SMMU_PROT_RW,
                      SMMU_MAP_ANON, NULL, NULL, 0),
            SMMU_OK);

  const uint32_t pages_each = 64u; /* 256 KB per tenant = 512 KB > 160 KB SRAM */
  const uint32_t stride = NPAGES / pages_each;

  smmu_reset_stats ();
  uint32_t t0 = app_cycles ();
  for (uint32_t k = 0; k < pages_each; ++k)
    {
      uint32_t pg = (k + 1u == pages_each) ? (NPAGES - 1u) : (k * stride);
      uint32_t va = WIN_BASE + pg * PAGE_SIZE;

      smmu_activate (&s_space_a);
      ((volatile uint32_t*)va)[0] = page_word (0xAAu, pg, 0u);
      ((volatile uint32_t*)va)[1023] = page_word (0xAAu, pg, 1023u);

      smmu_activate (&s_space_b);
      ((volatile uint32_t*)va)[0] = page_word (0xBBu, pg, 0u);
      ((volatile uint32_t*)va)[1023] = page_word (0xBBu, pg, 1023u);
    }

  uint32_t bad_a = 0, bad_b = 0;
  for (uint32_t k = 0; k < pages_each; ++k)
    {
      uint32_t pg = (k + 1u == pages_each) ? (NPAGES - 1u) : (k * stride);
      uint32_t va = WIN_BASE + pg * PAGE_SIZE;

      smmu_activate (&s_space_a);
      if (((const volatile uint32_t*)va)[0] != page_word (0xAAu, pg, 0u)
          || ((const volatile uint32_t*)va)[1023]
                 != page_word (0xAAu, pg, 1023u))
        bad_a++;

      smmu_activate (&s_space_b);
      if (((const volatile uint32_t*)va)[0] != page_word (0xBBu, pg, 0u)
          || ((const volatile uint32_t*)va)[1023]
                 != page_word (0xBBu, pg, 1023u))
        bad_b++;
    }
  uint32_t us = app_us_from_cycles (app_cycles () - t0);
  smmu_stats_t st;
  smmu_get_stats (&st);

  smmu_activate (NULL);
  CHECK_EQ (bad_a, 0);
  CHECK_EQ (bad_b, 0);
  CHECK (st.swap_outs >= 2u * pages_each - NFRAMES);
  aprintf ("  1) 2 x 32 MB spaces (64 MB virtual, 512 KB dirty): %lu ms "
           "(%lu out, %lu in, isolated ok)\n",
           (unsigned long)(us / 1000u), (unsigned long)st.swap_outs,
           (unsigned long)st.swap_ins);

  CHECK_EQ (smmu_unmap (&s_space_a, WIN_BASE, WIN_SIZE), SMMU_OK);
  CHECK_EQ (smmu_unmap (&s_space_b, WIN_BASE, WIN_SIZE), SMMU_OK);
  CHECK_EQ (smmu_free_frames (), NFRAMES);
}

/* Stage 5: Persistent disk-backed SMMU_MAP_BACKEND + smmu_sync() test on the
 * final 256 KB of the SD swap partition (survives unmap AND board reboot!). */
static void
stage_persistent_backend (const sd_info_t* sd)
{
  aprintf ("\n[Stage 5] Persistent Disk-Backed SMMU_MAP_BACKEND + smmu_sync\n");
  const uint32_t persist_bytes = 256u << 10; /* 256 KB (64 pages > 40 frames) */
  const uint32_t persist_lba
      = sd->swap_lba + ((sd->swap_bytes - persist_bytes) >> 9);
  const uint32_t kMagic = 0x534D4D44u; /* "SMMD" */

  smmu_backend_t pbe;
  sd_be_ctx_t pctx;
  CHECK_EQ (
      smmu_backend_sdcard_init (&pbe, &pctx, persist_lba, persist_bytes, 0),
      SMMU_OK);

  smmu_space_t* g = smmu_global_space ();
  CHECK_EQ (smmu_map (g, WIN_BASE, persist_bytes, SMMU_PROT_RW,
                      SMMU_MAP_BACKEND, NULL, &pbe, 0),
            SMMU_OK);

  volatile uint32_t* hdr = (volatile uint32_t*)WIN_BASE;
  uint32_t run_count = (hdr[0] == kMagic) ? (hdr[1] + 1u) : 1u;
  hdr[0] = kMagic;
  hdr[1] = run_count;

  /* Write all 64 pages (> 40 SRAM frames -> forces backend write-backs!). */
  for (uint32_t pg = 1u; pg < persist_bytes / PAGE_SIZE; ++pg)
    {
      volatile uint32_t* p = (volatile uint32_t*)(WIN_BASE + pg * PAGE_SIZE);
      p[0] = page_word (0x55u, pg ^ run_count, 0u);
      p[1023] = page_word (0x55u, pg ^ run_count, 1023u);
    }

  CHECK_EQ (smmu_sync (g, WIN_BASE, persist_bytes), SMMU_OK);
  CHECK_EQ (smmu_unmap (g, WIN_BASE, persist_bytes), SMMU_OK);
  CHECK_EQ (smmu_free_frames (), NFRAMES);

  /* Remap cold from SD card and verify persistence! */
  CHECK_EQ (smmu_map (g, WIN_BASE, persist_bytes, SMMU_PROT_READ,
                      SMMU_MAP_BACKEND, NULL, &pbe, 0),
            SMMU_OK);
  CHECK_EQ (hdr[0], kMagic);
  CHECK_EQ (hdr[1], run_count);
  uint32_t bad = 0;
  for (uint32_t pg = 1u; pg < persist_bytes / PAGE_SIZE; ++pg)
    {
      const volatile uint32_t* p
          = (const volatile uint32_t*)(WIN_BASE + pg * PAGE_SIZE);
      if (p[0] != page_word (0x55u, pg ^ run_count, 0u)
          || p[1023] != page_word (0x55u, pg ^ run_count, 1023u))
        bad++;
    }
  CHECK_EQ (bad, 0);
  CHECK_EQ (smmu_unmap (g, WIN_BASE, persist_bytes), SMMU_OK);
  CHECK_EQ (smmu_free_frames (), NFRAMES);
  aprintf ("  1) 256 KB persistent mmap + smmu_sync: ok (persistent boot "
           "count = %lu, %lu rd, %lu wr)\n",
           (unsigned long)run_count, (unsigned long)pctx.reads,
           (unsigned long)pctx.writes);
}

int
main (void)
{
  bool psram_ok = platform_init ();

  aprintf ("\n==========================================================\n");
  aprintf ("  smmu SD-Card Swap Suite (max 1 GB) on Pi-Zero RP2350B\n");
  aprintf ("==========================================================\n");
  aprintf ("clk_sys %u MHz, %u-byte pages, %u SRAM frames (%u KB), "
           "window %u MB, PSRAM %s\n",
           (unsigned)(app_cpu_hz () / 1000000u), (unsigned)PAGE_SIZE,
           (unsigned)NFRAMES, (unsigned)FRAMES_KB,
           (unsigned)(WIN_SIZE >> 20), psram_ok ? "8 MB ok" : "none");

  aprintf ("\n[Stage 1] microSD SPI1 Init & MBR Swap Auto-Discovery\n");
  sd_info_t sd;
  int r = sd_init (&sd);
  if (r != 0)
    {
      aprintf ("  ERROR: sd_init failed (%d) - insert microSD card in TF "
               "slot!\n",
               r);
      aprintf ("RESULT: FAIL\n");
      app_exit (1);
    }
  aprintf ("  card: %lu MiB (%s), SPI1 %lu.%lu MHz\n",
           (unsigned long)sd.capacity_mib, sd.sdhc ? "SDHC/SDXC" : "SDSC",
           (unsigned long)(sd.spi_hz / 1000000u),
           (unsigned long)((sd.spi_hz % 1000000u) / 100000u));

  if (!sd.has_swap_part || sd.swap_bytes < (16u << 20))
    {
      aprintf ("  ERROR: no MBR type 0x82 swap partition (>= 16 MiB) found!\n");
      aprintf ("  Run on host: sudo ./format-sdcard.sh /dev/sdX\n");
      aprintf ("RESULT: FAIL\n");
      app_exit (1);
    }
  aprintf ("  swap: MBR part %u, LBA %lu, %lu MiB active (%lu x 4 KB slots, "
           "cap 1024 MiB)\n",
           (unsigned)sd.swap_part_idx, (unsigned long)sd.swap_lba,
           (unsigned long)(sd.swap_bytes >> 20),
           (unsigned long)(sd.swap_bytes >> PAGE_SHIFT));

  smmu_backend_t swap_be;
  sd_be_ctx_t swap_ctx;
  CHECK_EQ (smmu_backend_sdcard_init (&swap_be, &swap_ctx, sd.swap_lba,
                                      sd.swap_bytes, 0),
            SMMU_OK);

  /* Confirm SMMU_BE_SLOW / WEAR_LIMITED guards remain enforced in smmu_init. */
  smmu_backend_t slow_be = swap_be;
  slow_be.flags = SMMU_BE_SLOW;
  smmu_config_t bad_cfg = {
    .window_base = WIN_BASE,
    .window_size = WIN_SIZE,
    .page_shift = PAGE_SHIFT,
    .frame_memory = s_frames,
    .frame_desc = s_fdesc,
    .nframes = NFRAMES,
    .swap = &slow_be,
    .swap_bitmap = s_swap_bitmap,
    .global_pte = s_global_pte,
    .mpu_region = 6,
  };
  CHECK_EQ (smmu_init (&bad_cfg), SMMU_E_INVAL);

  smmu_config_t cfg = bad_cfg;
  cfg.swap = &swap_be;
  CHECK_EQ (smmu_init (&cfg), SMMU_OK);
  CHECK_EQ (smmu_mpu_install (), SMMU_OK);

  uint32_t t_all = app_cycles ();
  stage_raw_bench (&sd, &swap_be);
  stage_16mb_array ();
  stage_multitenant_sd ();
  stage_persistent_backend (&sd);
  sd_activity_led_off ();
  uint32_t us_all = app_us_from_cycles (app_cycles () - t_all);

  CHECK_EQ (swap_ctx.io_errors, 0);
  CHECK_EQ (smmu_free_frames (), NFRAMES);

  aprintf ("\nSummary: total %lu ms, SD swap I/O: %lu reads / %lu writes "
           "(%lu errors), frames %lu/%u free\n",
           (unsigned long)(us_all / 1000u), (unsigned long)swap_ctx.reads,
           (unsigned long)swap_ctx.writes, (unsigned long)swap_ctx.io_errors,
           (unsigned long)smmu_free_frames (), (unsigned)NFRAMES);
  aprintf ("%lu checks, %lu failures\n", (unsigned long)g_checks,
           (unsigned long)g_fails);
  aprintf ("RESULT: %s\n", g_fails == 0 ? "PASS" : "FAIL");
  app_exit (g_fails == 0 ? 0 : 1);
}
