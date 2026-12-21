/*
 * overlay_main.c - Level-2A paged app with an explicit overlay window.
 *
 * The base app reserves eight overlay-window pages after its own five pages
 * (13 of the 16 arena pages).  At run time it loads overlay A, runs it,
 * loads overlay B at the same fixed window address, then reloads overlay A
 * (cached in the Flash app store and swapped back in).  Main + A + B are
 * 5 + 8 + 8 = 21 logical code pages (> the 16-page no-PSRAM / 128-page PSRAM arena), proving
 * that explicit overlays extend paged code beyond the physical arena.
 */
#include <unix_abi.h>
#include <unix.h>

#ifndef OVL_A_NAME
#define OVL_A_NAME "paged-ovl-a-arm.elf"
#endif
#ifndef OVL_B_NAME
#define OVL_B_NAME "paged-ovl-b-arm.elf"
#endif

typedef int (*ovl_entry_fn) (const unix_api_t* sys, uint32_t arg);

UNIX_APP_NEEDS (.stack = 4096, .heap = 1024, .thread_stack = 1024,
                .flags = UNIX_CODE_PAGED, .overlay_pages = 8);

static volatile uint32_t g_result;

__attribute__ ((used, aligned (4096), section (".rodata.paged_align")))
static const char g_overlay_ok[] = "PAGED OVERLAY OK";

#define BASE_FN(n, k)                                                         \
  __attribute__ ((noinline, aligned (4096), used)) static int base_fn##n     \
      (int x)                                                                 \
  {                                                                           \
    return x + (k);                                                           \
  }

BASE_FN (0, 1)
BASE_FN (1, 2)
BASE_FN (2, 4)

__attribute__ ((noinline, aligned (4096), used)) int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  const int seed = (int)(arg & 1u);
  const int base
      = base_fn0 (seed) + base_fn1 (seed) + base_fn2 (seed);
  if (base != 3 * seed + (1 + 2 + 4))
    return 1;

  const int want_a = 100 + 6 * seed + (1 + 2 + 4 + 8 + 16 + 32);
  const int want_b = 200 + 6 * seed + (2 + 4 + 8 + 16 + 32 + 64);

  ovl_entry_fn a = (ovl_entry_fn) sys->overlay_load (OVL_A_NAME);
  if (a == nullptr)
    return 2;
  const int ra1 = a (sys, arg);
  if (ra1 != want_a)
    return 3;

  ovl_entry_fn b = (ovl_entry_fn) sys->overlay_load (OVL_B_NAME);
  if (b == nullptr)
    return 4;
  const int rb1 = b (sys, arg);
  if (rb1 != want_b)
    return 5;

  /* Load A again: same fixed window, cached flash backing, swapped back. */
  a = (ovl_entry_fn) sys->overlay_load (OVL_A_NAME);
  if (a == nullptr)
    return 6;
  const int ra2 = a (sys, arg);
  if (ra2 != want_a)
    return 7;

  g_result = (uint32_t) (base + ra1 + rb1 + ra2);
  if (g_result != (uint32_t) (base + want_a + want_b + want_a))
    return 8;
  sys->puts (g_overlay_ok);
  return 0;
}
