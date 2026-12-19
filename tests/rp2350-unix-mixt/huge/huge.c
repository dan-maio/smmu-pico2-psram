/*
 * huge.c - an app larger than the 256 KB PSRAM app area (HUGE): 8,000
 * functions and a 128 KB constant table (huge_gen.c, written by gen.py).
 * Its loaded code arena is over 300 KB and its ELF file over 500 KB, so it
 * can only run through SCL's streamed relocation into flash XIP.
 * Returns its number of failed checks.
 */
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

#define HUGE_NFUNC 8000u
#define HUGE_NTAB  32768u
typedef uint32_t (*huge_fn) (uint32_t);
extern const huge_fn  huge_fns[HUGE_NFUNC];
extern const uint32_t huge_tab[HUGE_NTAB];

static int g_fail;

static void
check (int ok, const char* what)
{
  printf ("[%s] %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok)
    g_fail++;
}

int
main (void)
{
  unsigned bad = 0u;
  for (uint32_t i = 0u; i < HUGE_NFUNC; ++i)
    {
      const uint32_t x = i * 7u + 3u;
      if (huge_fns[i] (x) != x * (2u * i + 1u) + (i ^ (x >> (i % 7u))))
        bad++;
    }
  check (bad == 0u, "HUGE: all 8000 functions return the right value");
  bad = 0u;
  for (uint32_t j = 0u; j < HUGE_NTAB; ++j)
    if (huge_tab[j] != j * 2654435761u)
      bad++;
  check (bad == 0u, "HUGE: all 32768 table words are right");
  printf ("HUGE: %d failed\n", g_fail);
  return g_fail;
}
