/*
 * overlay_a.c - Level-2A code-VMEM overlay image fixture (read-only).
 *
 * Built with UNIX_CODE_OVERLAY and linked at the parent paged app's reserved
 * overlay-window base by sys_overlay_load().  Six page-aligned helper
 * functions plus overlay_entry occupy seven RX pages; the aligned .rodata
 * tag adds one fixed page (eight pages total, matching the parent window).
 * No writable data and no library calls: the overlay is self-contained and
 * uses only its stack and the syscall table passed by the parent.
 */
#include <unix_abi.h>
#include <unix.h>

UNIX_APP_NEEDS (.stack = 1024, .heap = 0, .thread_stack = 512,
                .flags = UNIX_CODE_OVERLAY);

__attribute__ ((used, aligned (4096), section (".rodata.paged_align")))
static const char g_overlay_a_tag[4] = { 'O', 'V', 'L', 'A' };

#define OVL_FN(n, k)                                                          \
  __attribute__ ((noinline, aligned (4096), used)) static int ovl_a_##n      \
      (int x)                                                                 \
  {                                                                           \
    return x + (k);                                                           \
  }

OVL_FN (0, 1)
OVL_FN (1, 2)
OVL_FN (2, 4)
OVL_FN (3, 8)
OVL_FN (4, 16)
OVL_FN (5, 32)

__attribute__ ((noinline, aligned (4096), used)) int
overlay_entry (const unix_api_t* sys, uint32_t arg)
{
  (void)sys;
  const int seed = (int)(arg & 1u);
  const int want = 6 * seed + (1 + 2 + 4 + 8 + 16 + 32);
  int       have = ovl_a_0 (seed) + ovl_a_1 (seed) + ovl_a_2 (seed)
                   + ovl_a_3 (seed) + ovl_a_4 (seed) + ovl_a_5 (seed);
  if (have != want || g_overlay_a_tag[0] != 'O' || g_overlay_a_tag[3] != 'A')
    return -1;
  return 100 + have;
}
