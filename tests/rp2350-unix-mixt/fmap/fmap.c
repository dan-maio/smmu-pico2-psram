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
 *   - both return NULL for a name that is not stored.
 * It returns its number of failed checks (0: all pass).
 */
#include "unix.h"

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
  check (m != NULL && (uint32_t)(uintptr_t)m >= 0x10000000u
             && (uint32_t)(uintptr_t)m < 0x11000000u,
         "sys_flash_map: an address in the flash window");
  check (m != NULL && sz == FMAP_SIZE && same_bytes (m, sz),
         "sys_flash_map: every byte read in place");
  check (sys_flash_map ("NOSUCH.DAT", &sz) == NULL,
         "sys_flash_map: NULL for a name not stored");

  sz         = 0u;
  uint8_t* v = (uint8_t*)sys_flash_mmap (FMAP_NAME, &sz);
  check (v != NULL && sz == FMAP_SIZE, "sys_flash_mmap: a view of " FMAP_NAME ", its size");
  check (v != NULL && (uint32_t)(uintptr_t)v >= 0x60000000u
             && (uint32_t)(uintptr_t)v < 0x70000000u,
         "sys_flash_mmap: an address in the VRAM window");
  check (v != NULL && sz == FMAP_SIZE && same_bytes (v, sz),
         "sys_flash_mmap: every byte through the view");
  check (v != NULL && munmap (v, sz) == 0, "munmap of the view");
  check (sys_flash_mmap ("NOSUCH.DAT", &sz) == NULL,
         "sys_flash_mmap: NULL for a name not stored");

  printf ("FMAP: %d failed\n", g_fail);
  return g_fail;
}
