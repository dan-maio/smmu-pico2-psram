/*
 * insram.c - an app that asks for its code in SRAM (UNIX_CODE_IN_SRAM):
 *            exec loads it whole into its block of the SRAM pool, never
 *            into the PSRAM app area or the flash code cache. Both ISAs
 *            (native, or a guest on Core 1).
 *
 * It checks where its code and its globals are, and that its code runs
 * (a small loop), and returns its number of failed checks.
 */
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

UNIX_APP_NEEDS (.flags = UNIX_CODE_IN_SRAM);

static int      g_fail;
static uint32_t g_data = 0x12345678u; /* .data */
static uint32_t g_bss[4];             /* .bss */

static void
check (int ok, const char* what)
{
  printf ("[%s] %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok)
    g_fail++;
}

static int
in_sram (const void* p)
{
#ifdef __linux__
  (void)p;
  return 1; /* host Linux: ordinary process memory */
#else
  const uint32_t a = (uint32_t)(uintptr_t)p;
  return a >= 0x20000000u && a < 0x20080000u;
#endif
}

static uint32_t
sum_to (uint32_t n)
{
  uint32_t s = 0u;
  for (uint32_t i = 1u; i <= n; ++i)
    s += i;
  return s;
}

int
main (void)
{
  check (in_sram ((const void*)(uintptr_t)&sum_to), "its code is in SRAM");
  check (in_sram (&g_data) && g_data == 0x12345678u, "its .data is in SRAM, initialised");
  check (in_sram (g_bss) && g_bss[0] == 0u && g_bss[3] == 0u, "its .bss is in SRAM, zero");
  check (sum_to (100u) == 5050u, "its code runs from SRAM");
  printf ("INSRAM: %d failed\n", g_fail);
  return g_fail;
}
