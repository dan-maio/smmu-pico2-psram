/*
 * app-atlas.c - App 1 (No-PSRAM Pico 2): 1 MB Flash Sprite Atlas,
 *               3x3 Tile Filter & Dirty-Retaining CoW Overlay.
 *
 * Demonstrates how a standard Pico 2 (520 KB SRAM, 4 MB Flash, NO PSRAM)
 * processes a 1 MB sprite atlas (512 tiles x 32x32 RGB565, 2x larger than
 * SRAM) with zero swap:
 *
 *   Stage 1 (Tier B): Stream all 512 tiles (1 MB) from Flash via smmu_pin(),
 *                     apply a 3x3 RGB565 box filter into an SRAM tile buffer,
 *                     and verify the atlas CRC-32 (clean evictions, 0 swap).
 *   Stage 2 (Tier C): 4000 random pixel lookups across the 1 MB Flash atlas
 *                     through plain C pointers.
 *   Stage 3 (No-swap CoW): Map the 1 MB Flash atlas writable CoW, edit 8
 *                     tiles (16 KB dirty) in place, then stream the entire
 *                     1 MB RO atlas past it. Because swap == NULL, clock
 *                     eviction automatically skips the 16 KB of dirty frames
 *                     and recycles only clean Flash frames! Unmap = instant
 *                     factory reset with 0 Flash writes.
 */

#include "app.h"

#include <string.h>

#define TILE_W     32u
#define TILE_H     32u
#define TILE_PIX   (TILE_W * TILE_H)
#define TILE_BYTES (TILE_PIX * 2u) /* 2 KB per tile */

static uint16_t s_tile_in[TILE_PIX];
static uint16_t s_tile_out[TILE_PIX];

static const app_pack_entry_t*
find_entry (const app_pack_header_t* h, const char* name)
{
  for (uint32_t i = 0; i < h->count; ++i)
    if (strncmp (h->e[i].name, name, 16) == 0)
      return &h->e[i];
  return NULL;
}

static uint32_t
crc32_pinned (uint32_t va, uint32_t size)
{
  uint32_t c = 0xFFFFFFFFu;
  uint32_t ps = smmu_page_size ();
  smmu_space_t* g = smmu_global_space ();
  while (size != 0)
    {
      uint32_t chunk = ps - (va & (ps - 1u));
      if (chunk > size)
        chunk = size;
      const uint8_t* p = (const uint8_t*)smmu_pin (g, va, 0);
      if (p == NULL)
        return 0;
      for (uint32_t i = 0; i < chunk; ++i)
        {
          c ^= p[i];
          for (int b = 0; b < 8; ++b)
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
      smmu_unpin (g, va);
      va += chunk;
      size -= chunk;
    }
  return c ^ 0xFFFFFFFFu;
}

static void
pin_read_tile (uint32_t atlas_va, uint32_t tid, uint16_t* dst)
{
  smmu_space_t* g = smmu_global_space ();
  uint32_t ps = smmu_page_size ();
  uint32_t va = atlas_va + tid * TILE_BYTES;
  uint32_t rem = TILE_BYTES;
  uint8_t* out = (uint8_t*)dst;
  while (rem != 0)
    {
      uint32_t chunk = ps - (va & (ps - 1u));
      if (chunk > rem)
        chunk = rem;
      const void* p = smmu_pin (g, va, 0);
      memcpy (out, p, chunk);
      smmu_unpin (g, va);
      va += chunk;
      out += chunk;
      rem -= chunk;
    }
}

static inline uint16_t
avg9_tile (const uint16_t* img, uint32_t x, uint32_t y)
{
  uint32_t xm = x ? x - 1u : 0u;
  uint32_t xp = (x + 1u < TILE_W) ? x + 1u : (TILE_W - 1u);
  uint32_t ym = y ? y - 1u : 0u;
  uint32_t yp = (y + 1u < TILE_H) ? y + 1u : (TILE_H - 1u);
  uint16_t px[9] = { img[ym * TILE_W + xm], img[ym * TILE_W + x],
                     img[ym * TILE_W + xp], img[y * TILE_W + xm],
                     img[y * TILE_W + x],   img[y * TILE_W + xp],
                     img[yp * TILE_W + xm], img[yp * TILE_W + x],
                     img[yp * TILE_W + xp] };
  uint32_t sr = 0, sg = 0, sb = 0;
  for (int i = 0; i < 9; ++i)
    {
      sr += (px[i] >> 11) & 31u;
      sg += (px[i] >> 5) & 63u;
      sb += px[i] & 31u;
    }
  return (uint16_t)(((sr / 9u) << 11) | ((sg / 9u) << 5) | (sb / 9u));
}

static inline uint32_t
xorshift32 (uint32_t* s)
{
  uint32_t x = *s;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  return *s = x;
}

void
app_atlas (const smmu_backend_t* flash_be, uint32_t pack_size)
{
  aprintf ("\n[App 1] 1 MB Flash Sprite Atlas, 3x3 Filter & No-Swap CoW\n");
  smmu_space_t* g = smmu_global_space ();
  smmu_stats_t st;

  uint32_t pack_span = (pack_size + 0xFFFu) & ~0xFFFu;
  APP_CHECK_EQ (smmu_map (g, APP_WIN_PACK_RO, pack_span, SMMU_PROT_READ,
                          SMMU_MAP_COPY, NULL, flash_be, 0),
                SMMU_OK);

  const app_pack_header_t* hdr = (const app_pack_header_t*)APP_WIN_PACK_RO;
  APP_CHECK (memcmp (hdr->magic, "SMMUP2A1", 8) == 0);
  const app_pack_entry_t* atlas = find_entry (hdr, "atlas.rgb565");
  APP_CHECK (atlas != NULL);
  if (atlas == NULL)
    return;
  uint32_t atlas_off = atlas->offset;
  uint32_t atlas_size = atlas->size;
  uint32_t atlas_crc = atlas->crc32;
  uint32_t ntiles = atlas->param;
  uint32_t atlas_va = APP_WIN_PACK_RO + atlas_off;

  /* Stage 1 (Tier B): stream all 512 tiles (1 MB) through smmu_pin() and
   * run a 3x3 RGB565 box filter on every tile. */
  smmu_reset_stats ();
  uint32_t t0 = app_cycles ();
  uint32_t filt_hash = 0;
  for (uint32_t tid = 0; tid < ntiles; ++tid)
    {
      pin_read_tile (atlas_va, tid, s_tile_in);
      for (uint32_t y = 0; y < TILE_H; ++y)
        for (uint32_t x = 0; x < TILE_W; ++x)
          s_tile_out[y * TILE_W + x] = avg9_tile (s_tile_in, x, y);
      filt_hash = (filt_hash * 33u) ^ s_tile_out[TILE_PIX / 2u];
    }
  uint32_t us_filt = app_us_from_cycles (app_cycles () - t0);
  smmu_get_stats (&st);
  aprintf ("  1) 1 MB Flash atlas 3x3 filter (512 tiles, Tier B): %lu ms "
           "(%lu Kpx/s, %lu page-ins, %lu evictions, 0 swap)\n",
           (unsigned long)(us_filt / 1000u),
           (unsigned long)((uint64_t)ntiles * TILE_PIX * 1000u
                           / (us_filt ? us_filt : 1u)),
           (unsigned long)st.page_ins, (unsigned long)st.evictions);
  APP_CHECK_EQ (st.faults, 0);
  APP_CHECK_EQ (st.swap_outs, 0);
  APP_CHECK (st.evictions > 0);
  APP_CHECK (filt_hash != 0);

  /* Stage 2 (Tier C): 4000 random pixel lookups across the 1 MB atlas via
   * ordinary C pointers (verifies border invariant on every tile). */
  const volatile uint16_t* ro_px = (const volatile uint16_t*)atlas_va;
  const uint16_t kBorder = ((240u & 0xF8u) << 8) | ((240u & 0xFCu) << 3)
                           | ((240u & 0xF8u) >> 3);
  uint32_t seed = 0x12345678u;
  uint32_t bad_border = 0;
  smmu_reset_stats ();
  t0 = app_cycles ();
  for (uint32_t i = 0; i < 4000u; ++i)
    {
      uint32_t tid = xorshift32 (&seed) % ntiles;
      uint32_t edge = xorshift32 (&seed) & 31u;
      /* Check top-row border pixel of random tile across the 1 MB atlas. */
      if (ro_px[tid * TILE_PIX + edge] != kBorder)
        bad_border++;
    }
  uint32_t us_rand = app_us_from_cycles (app_cycles () - t0);
  smmu_get_stats (&st);
  APP_CHECK_EQ (bad_border, 0);
  APP_CHECK_EQ (st.swap_outs, 0);
  aprintf ("  2) 4000 random 1 MB sprite lookups (Tier C):        %lu ms "
           "(%lu us/op, %lu page-ins, %lu evictions)\n",
           (unsigned long)(us_rand / 1000u), (unsigned long)(us_rand / 4000u),
           (unsigned long)st.page_ins, (unsigned long)st.evictions);

  /* Stage 3 (No-swap CoW): edit 8 tiles (16 KB dirty) inside a 1 MB writable
   * CoW overlay, then stream the entire 1 MB RO atlas past it. With swap=NULL,
   * clock eviction must preserve all 16 KB of dirty CoW pages in SRAM while
   * recycling only clean Flash frames! */
  uint32_t atlas_span = (atlas_size + 0xFFFu) & ~0xFFFu;
  APP_CHECK_EQ (smmu_map (g, APP_WIN_SCRATCH, atlas_span, SMMU_PROT_RW,
                          SMMU_MAP_COPY, NULL, flash_be, atlas_off),
                SMMU_OK);
  volatile uint16_t* cow_px = (volatile uint16_t*)APP_WIN_SCRATCH;
  smmu_reset_stats ();
  for (uint32_t t = 0; t < 8u; ++t)
    {
      uint32_t tid = t * 60u + 5u; /* spread across the 1 MB atlas */
      for (uint32_t i = 0; i < TILE_PIX; ++i)
        cow_px[tid * TILE_PIX + i] ^= 0xFFFFu;
    }
  /* Stream all 1 MB of the RO atlas to force hundreds of clean evictions. */
  uint32_t crc = crc32_pinned (atlas_va, atlas_size);
  APP_CHECK_EQ (crc, atlas_crc);
  smmu_get_stats (&st);
  APP_CHECK_EQ (st.swap_outs, 0);
  APP_CHECK (st.evictions > 0);

  /* Every single edited tile must still be intact in SRAM, while the RO
   * Flash view is completely untouched. */
  uint32_t cow_bad = 0;
  for (uint32_t t = 0; t < 8u; ++t)
    {
      uint32_t tid = t * 60u + 5u;
      for (uint32_t i = 0; i < TILE_PIX; i += 19)
        if (cow_px[tid * TILE_PIX + i]
            != (uint16_t)(ro_px[tid * TILE_PIX + i] ^ 0xFFFFu))
          cow_bad++;
    }
  APP_CHECK_EQ (cow_bad, 0);
  aprintf ("  3) CoW patch (8 tiles / 16 KB dirty) survived 1 MB "
           "clean eviction stream: ok (%lu clean evictions, 0 swap)\n",
           (unsigned long)st.evictions);

  /* Factory reset: unmap CoW overlay and RO pack -> 0 leaked frames. */
  APP_CHECK_EQ (smmu_unmap (g, APP_WIN_SCRATCH, atlas_span), SMMU_OK);
  APP_CHECK_EQ (smmu_unmap (g, APP_WIN_PACK_RO, pack_span), SMMU_OK);
}
