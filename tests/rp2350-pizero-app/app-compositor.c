/*
 * app-compositor.c - App 1: 4 MB RGB565 Tile Compositor & 3x3 Image Filter.
 *
 * Manages two 1024x1024 RGB565 framebuffers (2 MB input + 2 MB output = 4 MB
 * virtual working set, ~8x larger than the RP2350's 520 KB SRAM) plus a
 * 256 KB read-only sprite/tile atlas in flash:
 *
 *   Stage 1 (Tier B): Tile-map blit (32x32 grid of 32x32 tiles) from flash
 *                     into the 2 MB input canvas via smmu_pin().
 *   Stage 2 (Tier C): Sparse vector UI overlay (crosshairs, frames, circles)
 *                     drawn through ordinary C pointers into the 2 MB canvas.
 *   Stage 3 (Tier B): Full 1024x1024 3x3 box filter into the 2 MB output
 *                     canvas using a 3-row SRAM line ring and smmu_pin().
 *   Stage 4 (CoW):    Writable CoW tile-sheet patch, eviction to PSRAM swap,
 *                     verification that flash stayed untouched, factory reset.
 */

#include "app.h"

#include <string.h>

#define IMG_W      1024u
#define IMG_H      1024u
#define IMG_BYTES  (IMG_W * IMG_H * 2u) /* 2 MB */
#define TILE_W     32u
#define TILE_H     32u
#define TILE_BYTES (TILE_W * TILE_H * 2u) /* 2 KB per tile */
#define GRID_W     (IMG_W / TILE_W)       /* 32 */
#define GRID_H     (IMG_H / TILE_H)       /* 32 */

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

static const app_pack_entry_t*
find_entry (const app_pack_header_t* h, const char* name)
{
  for (uint32_t i = 0; i < h->count; ++i)
    if (strncmp (h->e[i].name, name, 16) == 0)
      return &h->e[i];
  return NULL;
}

/* Tier C: draw directly through a plain C pointer into the 2 MB canvas. */
static void
draw_hline (volatile uint16_t* fb, uint32_t x0, uint32_t x1, uint32_t y,
            uint16_t color)
{
  uint32_t row = y * IMG_W;
  for (uint32_t x = x0; x <= x1; ++x)
    fb[row + x] = color;
}

static void
draw_vline (volatile uint16_t* fb, uint32_t x, uint32_t y0, uint32_t y1,
            uint16_t color)
{
  for (uint32_t y = y0; y <= y1; ++y)
    fb[y * IMG_W + x] = color;
}

static void
draw_line (volatile uint16_t* fb, int x0, int y0, int x1, int y1,
           uint16_t color)
{
  int dx = x1 > x0 ? x1 - x0 : x0 - x1;
  int sx = x0 < x1 ? 1 : -1;
  int dy = -(y1 > y0 ? y1 - y0 : y0 - y1);
  int sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  for (;;)
    {
      fb[(uint32_t)y0 * IMG_W + (uint32_t)x0] = color;
      if (x0 == x1 && y0 == y1)
        break;
      int e2 = 2 * err;
      if (e2 >= dy)
        {
          err += dy;
          x0 += sx;
        }
      if (e2 <= dx)
        {
          err += dx;
          y0 += sy;
        }
    }
}

static void
draw_circle (volatile uint16_t* fb, int cx, int cy, int r, uint16_t color)
{
  int x = r, y = 0, err = 1 - r;
  while (x >= y)
    {
      fb[(uint32_t)(cy + y) * IMG_W + (uint32_t)(cx + x)] = color;
      fb[(uint32_t)(cy + x) * IMG_W + (uint32_t)(cx + y)] = color;
      fb[(uint32_t)(cy + x) * IMG_W + (uint32_t)(cx - y)] = color;
      fb[(uint32_t)(cy + y) * IMG_W + (uint32_t)(cx - x)] = color;
      fb[(uint32_t)(cy - y) * IMG_W + (uint32_t)(cx - x)] = color;
      fb[(uint32_t)(cy - x) * IMG_W + (uint32_t)(cx - y)] = color;
      fb[(uint32_t)(cy - x) * IMG_W + (uint32_t)(cx + y)] = color;
      fb[(uint32_t)(cy - y) * IMG_W + (uint32_t)(cx + x)] = color;
      ++y;
      if (err < 0)
        err += 2 * y + 1;
      else
        {
          --x;
          err += 2 * (y - x + 1);
        }
    }
}

/* Read one 2 KB row (1024 RGB565 pixels) from a virtual canvas via smmu_pin. */
static void
pin_read_row (uint32_t canvas_va, uint32_t y, uint16_t* dst)
{
  smmu_space_t* g = smmu_global_space ();
  uint32_t ps = smmu_page_size ();
  uint32_t va = canvas_va + y * IMG_W * 2u;
  uint32_t rem = IMG_W * 2u;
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

/* Write one 2 KB row into a virtual canvas via smmu_pin. */
static void
pin_write_row (uint32_t canvas_va, uint32_t y, const uint16_t* src)
{
  smmu_space_t* g = smmu_global_space ();
  uint32_t ps = smmu_page_size ();
  uint32_t va = canvas_va + y * IMG_W * 2u;
  uint32_t rem = IMG_W * 2u;
  const uint8_t* in = (const uint8_t*)src;
  while (rem != 0)
    {
      uint32_t chunk = ps - (va & (ps - 1u));
      if (chunk > rem)
        chunk = rem;
      void* p = smmu_pin (g, va, 1);
      memcpy (p, in, chunk);
      smmu_unpin (g, va);
      va += chunk;
      in += chunk;
      rem -= chunk;
    }
}

/* Fast RGB565 3x3 box average of 9 pixels. */
static inline uint16_t
avg9_rgb565 (const uint16_t* r0, const uint16_t* r1, const uint16_t* r2,
             uint32_t x)
{
  uint32_t xm = x ? x - 1u : 0u;
  uint32_t xp = (x + 1u < IMG_W) ? x + 1u : (IMG_W - 1u);
  uint16_t px[9] = { r0[xm], r0[x], r0[xp], r1[xm], r1[x],
                     r1[xp], r2[xm], r2[x], r2[xp] };
  uint32_t sr = 0, sg = 0, sb = 0;
  for (int i = 0; i < 9; ++i)
    {
      sr += (px[i] >> 11) & 31u;
      sg += (px[i] >> 5) & 63u;
      sb += px[i] & 31u;
    }
  return (uint16_t)(((sr / 9u) << 11) | ((sg / 9u) << 5) | (sb / 9u));
}

/* 3-row SRAM line ring + 1 output line (8 KB total SRAM working buffer). */
static uint16_t s_line[3][IMG_W];
static uint16_t s_out[IMG_W];

void
app_compositor (const smmu_backend_t* flash_be, uint32_t pack_size)
{
  aprintf ("\n[App 1] 4 MB RGB565 Tile Compositor & 3x3 Filter Engine\n");
  smmu_space_t* g = smmu_global_space ();
  smmu_stats_t st;

  uint32_t pack_span = (pack_size + 0xFFFu) & ~0xFFFu;
  APP_CHECK_EQ (smmu_map (g, APP_WIN_PACK_RO, pack_span, SMMU_PROT_READ,
                          SMMU_MAP_COPY, NULL, flash_be, 0),
                SMMU_OK);
  APP_CHECK_EQ (smmu_map (g, APP_WIN_CANVAS_IN, IMG_BYTES, SMMU_PROT_RW,
                          SMMU_MAP_ANON, NULL, NULL, 0),
                SMMU_OK);
  APP_CHECK_EQ (smmu_map (g, APP_WIN_CANVAS_OUT, IMG_BYTES, SMMU_PROT_RW,
                          SMMU_MAP_ANON, NULL, NULL, 0),
                SMMU_OK);

  const app_pack_header_t* hdr = (const app_pack_header_t*)APP_WIN_PACK_RO;
  APP_CHECK (memcmp (hdr->magic, "SMMUAPP1", 8) == 0);
  const app_pack_entry_t* tiles = find_entry (hdr, "tiles.rgb565");
  APP_CHECK (tiles != NULL);
  if (tiles == NULL)
    return;
  uint32_t tile_off = tiles->offset;
  uint32_t tile_size = tiles->size;
  uint32_t tile_crc = tiles->crc32;
  uint32_t ntiles = tiles->param;

  /* Stage 1 (Tier B): composite 32x32 grid of 32x32 tiles into 2 MB canvas. */
  smmu_reset_stats ();
  uint32_t t0 = app_cycles ();
  for (uint32_t y = 0; y < IMG_H; ++y)
    {
      uint32_t ty = y >> 5;
      uint32_t row_in_tile = y & 31u;
      for (uint32_t tx = 0; tx < GRID_W; ++tx)
        {
          uint32_t tid = (tx * 7u + ty * 13u) % ntiles;
          uint32_t src_va = APP_WIN_PACK_RO + tile_off + tid * TILE_BYTES
                            + row_in_tile * TILE_W * 2u;
          const void* tp = smmu_pin (g, src_va, 0);
          memcpy (&s_out[tx * TILE_W], tp, TILE_W * 2u);
          smmu_unpin (g, src_va);
        }
      pin_write_row (APP_WIN_CANVAS_IN, y, s_out);
    }
  uint32_t us_blit = app_us_from_cycles (app_cycles () - t0);
  smmu_get_stats (&st);
  aprintf ("  1) tile-map blit (1024x1024, 2 MB, Tier B pin): %lu ms "
           "(%lu KB/s, %lu page-ins, %lu swap-outs)\n",
           (unsigned long)(us_blit / 1000u),
           (unsigned long)((uint64_t)(IMG_BYTES / 1024u) * 1000000u
                           / (us_blit ? us_blit : 1u)),
           (unsigned long)st.page_ins, (unsigned long)st.swap_outs);
  APP_CHECK_EQ (st.faults, 0);
  APP_CHECK (st.swap_outs > 0);

  /* Stage 2 (Tier C): draw vector UI overlay directly via ordinary C pointers. */
  volatile uint16_t* fb = (volatile uint16_t*)APP_WIN_CANVAS_IN;
  const uint16_t kWhite = 0xFFFFu;
  const uint16_t kRed = 0xF800u;
  const uint16_t kGreen = 0x07E0u;
  smmu_reset_stats ();
  t0 = app_cycles ();
  draw_hline (fb, 16, IMG_W - 17, 16, kWhite);
  draw_hline (fb, 16, IMG_W - 17, IMG_H - 17, kWhite);
  draw_vline (fb, 16, 16, IMG_H - 17, kWhite);
  draw_vline (fb, IMG_W - 17, 16, IMG_H - 17, kWhite);
  draw_line (fb, 32, 32, 991, 991, kRed);
  draw_line (fb, 991, 32, 32, 991, kRed);
  draw_circle (fb, 512, 512, 240, kGreen);
  draw_circle (fb, 512, 512, 120, kWhite);
  uint32_t us_vec = app_us_from_cycles (app_cycles () - t0);
  smmu_get_stats (&st);
  aprintf ("  2) vector UI overlay (Tier C C pointers):       %lu ms "
           "(%lu faults, %lu page-ins, %lu swap-ins)\n",
           (unsigned long)(us_vec / 1000u), (unsigned long)st.faults,
           (unsigned long)st.page_ins, (unsigned long)st.swap_ins);
  APP_CHECK (st.faults > 6000u);
  APP_CHECK_EQ (fb[16u * IMG_W + 512u], kWhite);
  APP_CHECK_EQ (fb[512u * IMG_W + 512u], kRed);
  APP_CHECK_EQ (fb[512u * IMG_W + 512u + 240u], kGreen);

  /* Stage 3 (Tier B): 3x3 box filter over 2 MB -> 2 MB (4 MB total virtual). */
  smmu_reset_stats ();
  t0 = app_cycles ();
  pin_read_row (APP_WIN_CANVAS_IN, 0, s_line[0]);
  pin_read_row (APP_WIN_CANVAS_IN, 0, s_line[1]);
  pin_read_row (APP_WIN_CANVAS_IN, 1, s_line[2]);
  for (uint32_t y = 0; y < IMG_H; ++y)
    {
      const uint16_t* r0 = s_line[y % 3u];
      const uint16_t* r1 = s_line[(y + 1u) % 3u];
      const uint16_t* r2 = s_line[(y + 2u) % 3u];
      for (uint32_t x = 0; x < IMG_W; ++x)
        s_out[x] = avg9_rgb565 (r0, r1, r2, x);
      pin_write_row (APP_WIN_CANVAS_OUT, y, s_out);
      uint32_t next_y = (y + 2u < IMG_H) ? (y + 2u) : (IMG_H - 1u);
      pin_read_row (APP_WIN_CANVAS_IN, next_y, s_line[y % 3u]);
    }
  uint32_t us_filt = app_us_from_cycles (app_cycles () - t0);
  smmu_get_stats (&st);
  aprintf ("  3) 3x3 RGB565 filter (2 MB -> 2 MB, Tier B):    %lu ms "
           "(%lu Kpx/s, %lu swap-ins, %lu swap-outs)\n",
           (unsigned long)(us_filt / 1000u),
           (unsigned long)((uint64_t)IMG_W * IMG_H * 1000u
                           / (us_filt ? us_filt : 1u)),
           (unsigned long)st.swap_ins, (unsigned long)st.swap_outs);
  APP_CHECK_EQ (st.faults, 0);
  APP_CHECK (st.swap_ins > 0 && st.swap_outs > 0);

  /* Verify 64 sample points in CANVAS_OUT against exact 3x3 average of IN. */
  uint32_t bad_px = 0;
  for (uint32_t sy = 16; sy < IMG_H - 16; sy += 128)
    {
      pin_read_row (APP_WIN_CANVAS_IN, sy - 1u, s_line[0]);
      pin_read_row (APP_WIN_CANVAS_IN, sy, s_line[1]);
      pin_read_row (APP_WIN_CANVAS_IN, sy + 1u, s_line[2]);
      pin_read_row (APP_WIN_CANVAS_OUT, sy, s_out);
      for (uint32_t sx = 16; sx < IMG_W - 16; sx += 128)
        {
          uint16_t want = avg9_rgb565 (s_line[0], s_line[1], s_line[2], sx);
          if (s_out[sx] != want)
            bad_px++;
        }
    }
  APP_CHECK_EQ (bad_px, 0);

  /* Stage 4: CoW tile-sheet patch, eviction, and factory reset. */
  uint32_t tile_span = (tile_size + 0xFFFu) & ~0xFFFu;
  APP_CHECK_EQ (smmu_map (g, APP_WIN_SCRATCH, tile_span, SMMU_PROT_RW,
                          SMMU_MAP_COPY, NULL, flash_be, tile_off),
                SMMU_OK);
  volatile uint16_t* cow_tiles = (volatile uint16_t*)APP_WIN_SCRATCH;
  const volatile uint16_t* ro_tiles
      = (const volatile uint16_t*)(APP_WIN_PACK_RO + tile_off);

  smmu_reset_stats ();
  /* Patch tiles 3 and 7 (2 tiles = 4 KB) in place. */
  for (uint32_t i = 0; i < TILE_W * TILE_H; ++i)
    {
      cow_tiles[3u * TILE_W * TILE_H + i] ^= 0xFFFFu;
      cow_tiles[7u * TILE_W * TILE_H + i] ^= 0x5555u;
    }
  /* Force eviction by streaming 256 KB of CANVAS_OUT. */
  for (uint32_t y = 0; y < 128; ++y)
    pin_read_row (APP_WIN_CANVAS_OUT, y, s_out);
  smmu_get_stats (&st);
  APP_CHECK (st.swap_outs > 0);

  /* Verify patches survived swap while flash RO view is untouched. */
  uint32_t cow_bad = 0;
  for (uint32_t i = 0; i < TILE_W * TILE_H; i += 17)
    {
      if (cow_tiles[3u * TILE_W * TILE_H + i]
          != (uint16_t)(ro_tiles[3u * TILE_W * TILE_H + i] ^ 0xFFFFu))
        cow_bad++;
      if (cow_tiles[7u * TILE_W * TILE_H + i]
          != (uint16_t)(ro_tiles[7u * TILE_W * TILE_H + i] ^ 0x5555u))
        cow_bad++;
    }
  APP_CHECK_EQ (cow_bad, 0);
  APP_CHECK_EQ (crc32_pinned (APP_WIN_PACK_RO + tile_off, tile_size),
                tile_crc);
  aprintf ("  4) CoW tile patch + eviction + flash intact:    ok "
           "(%lu dirty pages swapped)\n",
           (unsigned long)st.swap_outs);

  /* Factory reset: unmap CoW overlay + canvases + RO pack. */
  APP_CHECK_EQ (smmu_unmap (g, APP_WIN_SCRATCH, tile_span), SMMU_OK);
  APP_CHECK_EQ (smmu_unmap (g, APP_WIN_CANVAS_OUT, IMG_BYTES), SMMU_OK);
  APP_CHECK_EQ (smmu_unmap (g, APP_WIN_CANVAS_IN, IMG_BYTES), SMMU_OK);
  APP_CHECK_EQ (smmu_unmap (g, APP_WIN_PACK_RO, pack_span), SMMU_OK);
}
