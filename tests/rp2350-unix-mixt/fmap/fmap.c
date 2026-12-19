/*
 * fmap.c - the data files of the flash app store, seen by an app
 *          (docs/new_app.md, "Data files in flash"). Both ISAs: native, or
 *          a guest on Core 1 (its calls go to Core 0 through the mailbox).
 *
 * The boot self-test writes FMAP.DAT (FMAP_SIZE bytes, byte i =
 * i * 13 + 5) to the SD card and stores it in flash (flash put), then runs
 * this app. It checks:
 *   - sys_flash_map: the XIP address and size; every byte;
 *   - sys_flash_mmap: a read-only view in the app's VRAM; every byte
 *     (each page is copied from flash at its first access); munmap;
 *   - sys_flash_mmap_rw: a private writable view (copy-on-write): its
 *     written bytes read back, also after 256 KB of other VRAM writes
 *     pushed its pages out to swap (32 frames); the file in flash and a
 *     second view unchanged;
 *   - all three return NULL for a name that is not stored.
 * It returns its number of failed checks (0: all pass).
 */
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

#define FMAP_NAME "FMAP.DAT"
#define FMAP_SIZE 10000u /* 3 pages: the view is copied in page by page */

static int g_fail;

static void
check (int ok, const char* what)
{
  printf ("[%s] %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok)
    g_fail++;
}

static int
in_flash_window (const void* p)
{
#ifdef __linux__
  (void)p;
  return 1; /* host Linux: ordinary process memory */
#else
  const uint32_t a = (uint32_t)(uintptr_t)p;
  return a >= 0x10000000u && a < 0x11000000u;
#endif
}

static int
in_vram_window (const void* p)
{
#ifdef __linux__
  (void)p;
  return 1; /* host Linux: ordinary process memory */
#else
  const uint32_t a = (uint32_t)(uintptr_t)p;
  return a >= 0x60000000u && a < 0x70000000u;
#endif
}

static int
same_bytes (const uint8_t* p, uint32_t n)
{
  for (uint32_t i = 0u; i < n; ++i)
    if (p[i] != (uint8_t)(i * 13u + 5u))
      {
        printf ("  byte %lu: 0x%02x, expected 0x%02x\n", (unsigned long)i,
                (unsigned)p[i], (unsigned)(uint8_t)(i * 13u + 5u));
        return 0;
      }
  return 1;
}

int
main (void)
{
  uint32_t       sz = 0u;
  const uint8_t* m  = (const uint8_t*)sys_flash_map (FMAP_NAME, &sz);
  check (m != NULL && sz == FMAP_SIZE, "sys_flash_map: " FMAP_NAME " found, its size");
  check (m != NULL && in_flash_window (m),
         "sys_flash_map: an address in the flash window");
  check (m != NULL && sz == FMAP_SIZE && same_bytes (m, sz),
         "sys_flash_map: every byte read in place");
  check (sys_flash_map ("NOSUCH.DAT", &sz) == NULL,
         "sys_flash_map: NULL for a name not stored");

  sz         = 0u;
  uint8_t* v = (uint8_t*)sys_flash_mmap (FMAP_NAME, &sz);
  check (v != NULL && sz == FMAP_SIZE, "sys_flash_mmap: a view of " FMAP_NAME ", its size");
  check (v != NULL && in_vram_window (v),
         "sys_flash_mmap: an address in the VRAM window");
  check (v != NULL && sz == FMAP_SIZE && same_bytes (v, sz),
         "sys_flash_mmap: every byte through the view");
  check (v != NULL && munmap (v, sz) == 0, "munmap of the view");
  check (sys_flash_mmap ("NOSUCH.DAT", &sz) == NULL,
         "sys_flash_mmap: NULL for a name not stored");

  /* Copy-on-write: change one byte in 64 (every page), then check. */
  sz         = 0u;
  uint8_t* w = (uint8_t*)sys_flash_mmap_rw (FMAP_NAME, &sz);
  check (w != NULL && sz == FMAP_SIZE && in_vram_window (w),
         "sys_flash_mmap_rw: a writable view of " FMAP_NAME " in VRAM, its size");
  int ok = w != NULL && sz == FMAP_SIZE;
  if (ok)
    for (uint32_t i = 0u; i < FMAP_SIZE; i += 64u)
      w[i] = (uint8_t)~(uint8_t)(i * 13u + 5u);
  int wrote = ok;
  for (uint32_t i = 0u; wrote && i < FMAP_SIZE; ++i)
    {
      const uint8_t orig = (uint8_t)(i * 13u + 5u);
      if (w[i] != ((i % 64u) == 0u ? (uint8_t)~orig : orig))
        wrote = 0;
    }
  check (wrote, "sys_flash_mmap_rw: the written bytes read back, the others unchanged");
  check (m != NULL && same_bytes (m, FMAP_SIZE),
         "sys_flash_mmap_rw: the file in flash unchanged");
  uint8_t* v2 = (uint8_t*)sys_flash_mmap (FMAP_NAME, &sz);
  check (v2 != NULL && same_bytes (v2, FMAP_SIZE),
         "sys_flash_mmap_rw: a second (read-only) view unchanged");
  if (v2 != NULL)
    munmap (v2, FMAP_SIZE);
  /* 256 KB of other VRAM, every page written: more than the 32 frames. */
  uint8_t* big = (uint8_t*)sys_vmalloc (256u * 1024u);
  if (big != NULL)
    for (uint32_t i = 0u; i < 256u * 1024u; i += 4096u)
      big[i] = (uint8_t)i;
  int kept = ok && big != NULL;
  for (uint32_t i = 0u; kept && i < FMAP_SIZE; i += 64u)
    if (w[i] != (uint8_t)~(uint8_t)(i * 13u + 5u))
      kept = 0;
  check (kept, "sys_flash_mmap_rw: the written bytes kept through swap");
  if (big != NULL)
    sys_vfree (big);
  check (w != NULL && munmap (w, FMAP_SIZE) == 0, "munmap of the writable view");
  check (sys_flash_mmap_rw ("NOSUCH.DAT", &sz) == NULL,
         "sys_flash_mmap_rw: NULL for a name not stored");

  printf ("FMAP: %d failed\n", g_fail);
  return g_fail;
}
