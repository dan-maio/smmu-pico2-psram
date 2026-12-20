/*
 * paged_main.c - normal libunix/main() app built with the page-separated
 * layout and run through the code-VMEM paged path. Unlike paged.c (which
 * defines app_entry directly), this uses crt0, printf, string functions and
 * ordinary main(argc, argv), proving the paged path works for a standard
 * libunix application.
 */
#include <unix_abi.h>
#include <unix.h>

UNIX_APP_NEEDS (.stack = 4096, .heap = 2048, .thread_stack = 1024,
                .flags = UNIX_CODE_PAGED);

static volatile uint32_t g_total;
static const char        g_ok[] = "PAGED MAIN OK\n";

/* 4 KB alignment for the output .rodata section (it is placed on a page of
 * its own after .text; no executable bytes are in it). */
__attribute__ ((used, aligned (4096), section (".rodata.paged_align")))
static const char g_ro_align[1] = { 0 };

#define PAGED_FN(n, k)                                                        \
  __attribute__ ((noinline, aligned (4096), used)) int page_fn##n (int x)     \
  {                                                                           \
    return x + (k);                                                           \
  }

PAGED_FN (0, 1)
PAGED_FN (1, 2)
PAGED_FN (2, 4)
PAGED_FN (3, 8)
PAGED_FN (4, 16)
PAGED_FN (5, 32)
PAGED_FN (6, 64)
PAGED_FN (7, 128)

__attribute__ ((aligned (4096), used)) int
main (int argc, char** argv)
{
  if (argc > 1 && argv[1] != nullptr && argv[1][0] == 'w')
    {
      printf ("PAGED WAIT\n");
      while (!sys_should_stop ())
        sleep (1);
      return 0;
    }
  (void)argv;
  int seed = argc > 0 ? (argc & 1) : 0;
  int sum  = page_fn0 (seed) + page_fn1 (seed) + page_fn2 (seed)
             + page_fn3 (seed) + page_fn4 (seed) + page_fn5 (seed)
             + page_fn6 (seed) + page_fn7 (seed);
  int want = 8 * seed + (1 + 2 + 4 + 8 + 16 + 32 + 64 + 128);
  g_total  = (uint32_t)sum;
  if (sum != want || strlen (g_ok) != 14u)
    return 1;
  printf ("%s", g_ok);
  return g_total == (uint32_t)want ? 0 : 1;
}
