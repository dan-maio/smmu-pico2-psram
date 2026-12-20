/*
 * paged.c - code-VMEM demand-paged app fixture.
 *
 * No libunix objects are linked: this app defines app_entry directly and
 * uses the unix_api_t passed by the OS. The build aligns every function to
 * 4 KB (-falign-functions=4096) and app_elf_paged.ld starts .rodata on a
 * fresh page. The OS paged loader links .text for a code-arena span, keeps
 * the RX pages as trap stubs, and leaves the fixed .rodata pages resident.
 */
#include <unix_abi.h>
#include <unix.h>

UNIX_APP_NEEDS (.stack = 4096, .heap = 1024, .thread_stack = 1024,
                .flags = UNIX_CODE_PAGED);

static volatile uint32_t g_result;

/* Force the output .rodata section alignment to 4 KB in the ET_REL layout,
 * so SCL places it on a fresh page after .text. */
__attribute__ ((used, aligned (4096), section (".rodata.paged_align")))
static const char g_ro_align[1] = { 0 };

#define PAGE_FN(n, k)                                                         \
  __attribute__ ((noinline, aligned (4096), used)) int page##n (int x)        \
  {                                                                           \
    return x + (k);                                                           \
  }

PAGE_FN (0, 1)
PAGE_FN (1, 2)
PAGE_FN (2, 4)
PAGE_FN (3, 8)
PAGE_FN (4, 16)
PAGE_FN (5, 32)
PAGE_FN (6, 64)
PAGE_FN (7, 128)

__attribute__ ((aligned (4096), used)) int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  const int seed = (int)(arg & 1u); /* unknown at build: no const-prop clones */
  const int want = 8 * seed + (1 + 2 + 4 + 8 + 16 + 32 + 64 + 128);
  int       have = page0 (seed);
  have += page1 (seed);
  have += page2 (seed);
  have += page3 (seed);
  have += page4 (seed);
  have += page5 (seed);
  have += page6 (seed);
  have += page7 (seed);
  g_result = (uint32_t)have;
  if (have == want && g_result == (uint32_t)want)
    sys->puts ("PAGED OK\n");
  else
    sys->puts ("PAGED FAIL\n");
  return (have == want) ? 0 : 1;
}
