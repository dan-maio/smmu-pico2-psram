/*
 * big.c - a big app (BIG): its code is well over 24 KB and its file over
 *         40 KB (big_gen.c, written by gen.py: 1,000 functions and a
 *         16 KB constant table). Both ISAs: native, or a guest on Core 1.
 *
 * It calls every function through a table of pointers and reads every
 * table word, and checks each against the same formula computed here.
 * Returns its number of failed checks.
 */
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

#define BIG_NFUNC 1000u
#define BIG_NTAB  4096u
typedef uint32_t (*big_fn) (uint32_t);
extern const big_fn   big_fns[BIG_NFUNC];
extern const uint32_t big_tab[BIG_NTAB];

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
  for (uint32_t i = 0u; i < BIG_NFUNC; ++i)
    {
      const uint32_t x = i * 7u + 3u;
      if (big_fns[i] (x) != x * (2u * i + 1u) + (i ^ (x >> (i % 7u))))
        bad++;
    }
  check (bad == 0u, "BIG: all 1000 functions return the right value");
  bad = 0u;
  for (uint32_t j = 0u; j < BIG_NTAB; ++j)
    if (big_tab[j] != j * 2654435761u)
      bad++;
  check (bad == 0u, "BIG: all 4096 table words are right");
  printf ("BIG: %d failed\n", g_fail);
  return g_fail;
}
