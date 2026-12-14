/*
 * scenario-assets.c - scenario 2: large read-only assets kept in flash,
 * used through the window with copy on write.
 *
 * The asset pack (tools/mkpack.py) is mapped once, read-only, as a COPY
 * mapping of the flash. Code reads it through ordinary pointers: the
 * directory, a sine table used for random lookups, an image, a text. Only
 * the pages actually touched are brought into SRAM frames, and clean pages
 * are simply dropped when the frames are needed again (the flash still has
 * them): no write ever goes to the flash.
 *
 * A second, writable COPY mapping of the image is then edited in place.
 * Edited pages become private: when evicted they go to the swap (PSRAM),
 * the flash and the read-only view keep the original.
 */

#include "test.h"

#include <smmu/smmu.h>

#include <stdbool.h>
#include <string.h>

typedef struct pack_entry
{
  char name[16];
  uint32_t offset;
  uint32_t size;
  uint32_t crc32;
  uint32_t param;
} pack_entry_t;

typedef struct pack_header
{
  char magic[8];
  uint32_t count;
  uint32_t total;
  pack_entry_t e[];
} pack_header_t;

static uint32_t crc_table[256];

static void
crc_init (void)
{
  for (uint32_t i = 0; i < 256; ++i)
    {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k)
        c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      crc_table[i] = c;
    }
}

/* CRC-32 reading whole words: one emulated access per 4 bytes. */
static uint32_t
crc32_words (const volatile uint32_t* p, uint32_t size)
{
  uint32_t c = 0xFFFFFFFFu;
  uint32_t n = size / 4;
  for (uint32_t i = 0; i < n; ++i)
    {
      uint32_t w = p[i];
      for (int k = 0; k < 4; ++k)
        c = crc_table[(c ^ (w >> (8 * k))) & 0xFF] ^ (c >> 8);
    }
  const volatile uint8_t* b = (const volatile uint8_t*)&p[n];
  for (uint32_t i = 0; i < (size & 3u); ++i)
    c = crc_table[(c ^ b[i]) & 0xFF] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}

/* The same through pinned pages (tier B): direct access, page by page. */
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
      const uint8_t* q = (const uint8_t*)smmu_pin (g, va, 0);
      if (q == NULL)
        return 0;
      for (uint32_t i = 0; i < chunk; ++i)
        c = crc_table[(c ^ q[i]) & 0xFF] ^ (c >> 8);
      smmu_unpin (g, va);
      va += chunk;
      size -= chunk;
    }
  return c ^ 0xFFFFFFFFu;
}

static const pack_entry_t*
find (const pack_header_t* h, const char* name)
{
  for (uint32_t i = 0; i < h->count; ++i)
    if (strncmp (h->e[i].name, name, 16) == 0)
      return &h->e[i];
  return NULL;
}

static uint32_t
xorshift (uint32_t* s)
{
  uint32_t x = *s;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  return *s = x;
}

void
scenario_assets (uint32_t win_ro, uint32_t win_cow, const void* pack,
                 uint32_t pack_size, const smmu_backend_t* be)
{
  tprintf ("\n[scenario 2] flash assets through copy-on-write mappings\n");
  crc_init ();
  smmu_space_t* g = smmu_global_space ();
  smmu_stats_t st;
  uint32_t t;

  uint32_t mapped = (pack_size + 0xFFFu) & ~0xFFFu;
  CHECK_EQ (smmu_map (g, win_ro, mapped, SMMU_PROT_READ, SMMU_MAP_COPY,
                      be ? NULL : pack, be, 0),
            SMMU_OK);
  smmu_reset_stats ();

  /* 1. The directory, read in place through the window. */
  const pack_header_t* h = (const pack_header_t*)win_ro;
  CHECK (memcmp (h->magic, "SMMUPACK", 8) == 0);
  CHECK_EQ (h->total, pack_size);
  uint32_t count = h->count;
  tprintf ("  pack at %p (%lu KB in flash), seen at 0x%08lx, %lu entries\n",
           pack, (unsigned long)(pack_size / 1024), (unsigned long)win_ro,
           (unsigned long)count);

  /* 2. Every entry checked, reading through the window (emulated). */
  for (uint32_t i = 0; i < count; ++i)
    {
      pack_entry_t e;
      memcpy (&e, (const void*)&h->e[i], sizeof e);
      t = tcycles ();
      uint32_t crc
          = crc32_words ((const volatile uint32_t*)(win_ro + e.offset),
                         e.size);
      t = tcycles () - t;
      tprintf ("  %-14s %7lu bytes  crc 0x%08lx %s", e.name,
               (unsigned long)e.size, (unsigned long)crc,
               crc == e.crc32 ? "ok" : "BAD");
      if (tcpu_hz ())
        tprintf ("  %lu us (%lu ns/word)\n",
                 (unsigned long)((uint64_t)t * 1000000u / tcpu_hz ()),
                 (unsigned long)((uint64_t)t * 1000000000u / tcpu_hz ()
                                 / (e.size / 4)));
      else
        tprintf ("\n");
      CHECK_EQ (crc, e.crc32);
    }
  smmu_get_stats (&st);
  tprintf ("  %lu emulated reads, %lu page-ins (copied from flash), "
           "%lu evictions, %lu swap writes\n",
           (unsigned long)st.reads, (unsigned long)st.page_ins,
           (unsigned long)st.evictions, (unsigned long)st.swap_outs);
  CHECK_EQ (st.swap_outs, 0); /* read-only: nothing ever written back */
  CHECK (st.copy_ins == st.page_ins);

  /* 3. The same check through pinned pages: tier B, direct access. */
  const pack_entry_t* noise = find (h, "noise.bin");
  CHECK (noise != NULL);
  if (noise != NULL)
    {
      uint32_t off = noise->offset, size = noise->size, crc0 = noise->crc32;
      t = tcycles ();
      uint32_t crc = crc32_pinned (win_ro + off, size);
      t = tcycles () - t;
      CHECK_EQ (crc, crc0);
      tprint_time ("  noise.bin via smmu_pin (per word)", t, size / 4);
    }

  /* 4. Random lookups in the sine table: a working set that fits. */
  const pack_entry_t* sine = find (h, "sine.q15");
  CHECK (sine != NULL);
  if (sine != NULL)
    {
      const volatile int16_t* tab
          = (const volatile int16_t*)(win_ro + sine->offset);
      uint32_t n = sine->param;
      uint32_t seed = 12345;
      int bad = 0;
      smmu_reset_stats ();
      t = tcycles ();
      for (int i = 0; i < 2000; ++i)
        {
          uint32_t k = xorshift (&seed) % (n / 4); /* first quadrant */
          int v = tab[k];
          int prev = k ? tab[k - 1] : -1;
          if (v < 0 || v < prev)
            bad++;
        }
      t = tcycles () - t;
      smmu_get_stats (&st);
      CHECK_EQ (bad, 0);
      CHECK_EQ (tab[0], 0);
      CHECK_EQ ((uint16_t)tab[n / 4], 32767);
      tprintf ("  2000 random sine lookups: %lu page-ins\n",
               (unsigned long)st.page_ins);
      tprint_time ("  random lookup (2 reads)", t, 2000);
    }

  /* 5. A writable copy of the image, edited in place. */
  const pack_entry_t* img = find (h, "gradient.gray");
  CHECK (img != NULL);
  if (img != NULL)
    {
      uint32_t off = img->offset, size = img->size, w = img->param;
      uint32_t crc0 = img->crc32;
      uint32_t span = (size + 0xFFFu) & ~0xFFFu;
      CHECK_EQ (smmu_map (g, win_cow, span, SMMU_PROT_RW, SMMU_MAP_COPY,
                          be ? NULL : (const uint8_t*)pack + off, be,
                          be ? off : 0),
                SMMU_OK);
      volatile uint8_t* pix = (volatile uint8_t*)win_cow;
      smmu_reset_stats ();

      /* Invert a square in the middle: a few rows, so a few pages. */
      uint32_t x0 = w / 4, y0 = w / 4, side = w / 8;
      for (uint32_t y = y0; y < y0 + side; ++y)
        for (uint32_t x = x0; x < x0 + side; ++x)
          pix[y * w + x] = (uint8_t)~pix[y * w + x];

      /* Stream the whole noise asset to push the edited pages out. */
      if (noise != NULL)
        (void)crc32_words ((const volatile uint32_t*)(win_ro + noise->offset),
                           noise->size);
      smmu_get_stats (&st);
      tprintf ("  edited a %lux%lu square: %lu pages went to swap\n",
               (unsigned long)side, (unsigned long)side,
               (unsigned long)st.swap_outs);
      CHECK (st.swap_outs > 0);

      /* The edits survived the eviction, and nothing else changed. */
      uint32_t bad = 0;
      const volatile uint8_t* orig
          = (const volatile uint8_t*)(win_ro + off);
      for (uint32_t y = y0 - 2; y < y0 + side + 2; ++y)
        for (uint32_t x = x0 - 2; x < x0 + side + 2; ++x)
          {
            bool in = y >= y0 && y < y0 + side && x >= x0 && x < x0 + side;
            uint8_t want = in ? (uint8_t)~orig[y * w + x] : orig[y * w + x];
            if (pix[y * w + x] != want)
              bad++;
          }
      CHECK_EQ (bad, 0);
      smmu_get_stats (&st);
      CHECK (st.swap_ins > 0);

      /* The flash is untouched: the source and the read-only view both
       * still have the original image. */
      CHECK_EQ (crc32_words ((const volatile uint32_t*)(win_ro + off), size),
                crc0);
      uint32_t c = 0xFFFFFFFFu;
      const uint8_t* src = (const uint8_t*)pack + off;
      for (uint32_t i = 0; i < size; ++i)
        c = crc_table[(c ^ src[i]) & 0xFF] ^ (c >> 8);
      CHECK_EQ (c ^ 0xFFFFFFFFu, crc0);
      CHECK (crc32_words ((const volatile uint32_t*)win_cow, size) != crc0);
      tprintf ("  edits kept after eviction; flash and read-only view "
               "unchanged\n");

      uint32_t slots = smmu_free_slots ();
      CHECK_EQ (smmu_unmap (g, win_cow, span), SMMU_OK);
      CHECK (smmu_free_slots () > slots); /* private copies released */
    }

  /* 6. The read-only view refuses writes. */
  g_segv_skip = 1;
  g_segv_count = 0;
  *(volatile uint32_t*)win_ro = 0;
  CHECK_EQ (g_segv_count, 1);
  CHECK_EQ (g_segv_last.reason, SMMU_FAULT_PROT);
  g_segv_skip = 0;
  CHECK (memcmp ((const void*)win_ro, "SMMUPACK", 8) == 0);

  CHECK_EQ (smmu_unmap (g, win_ro, mapped), SMMU_OK);
}
