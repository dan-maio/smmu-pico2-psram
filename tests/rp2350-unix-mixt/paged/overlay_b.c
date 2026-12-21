/*
 * overlay_b.c - second Level-2A overlay image, sharing the same fixed
 * overlay-window address as overlay_a.c.  Loading it replaces every page of
 * the previous overlay; its code is counted separately from the base app,
 * so app + overlay A + overlay B exceed the 16-page no-PSRAM / 128-page PSRAM code arena while
 * only one overlay occupies the window at a time.
 */
#include <unix_abi.h>
#include <unix.h>

UNIX_APP_NEEDS (.stack = 1024, .heap = 0, .thread_stack = 512,
                .flags = UNIX_CODE_OVERLAY);

__attribute__ ((used, aligned (4096), section (".rodata.paged_align")))
static const char g_overlay_b_tag[4] = { 'O', 'V', 'L', 'B' };

#define OVL_FN(n, k)                                                          \
  __attribute__ ((noinline, aligned (4096), used)) static int ovl_b_##n      \
      (int x)                                                                 \
  {                                                                           \
    return x + (k);                                                           \
  }

OVL_FN (0, 2)
OVL_FN (1, 4)
OVL_FN (2, 8)
OVL_FN (3, 16)
OVL_FN (4, 32)
OVL_FN (5, 64)

__attribute__ ((noinline, aligned (4096), used)) int
overlay_entry (const unix_api_t* sys, uint32_t arg)
{
  (void)sys;
  const int seed = (int)(arg & 1u);
  const int want = 6 * seed + (2 + 4 + 8 + 16 + 32 + 64);
  int       have = ovl_b_0 (seed) + ovl_b_1 (seed) + ovl_b_2 (seed)
                   + ovl_b_3 (seed) + ovl_b_4 (seed) + ovl_b_5 (seed);
  if (have != want || g_overlay_b_tag[0] != 'O' || g_overlay_b_tag[3] != 'B')
    return -1;
  return 200 + have;
}
