/*
 * test-util.c - helpers shared by the test programs.
 */
#include "test.h"

unsigned g_checks, g_failures;

void
tprint_time (const char* what, uint32_t cycles, uint32_t count)
{
  uint32_t hz = tcpu_hz ();
  if (hz == 0 || count == 0)
    return; /* no cycle counter (QEMU) */
  uint64_t ns = (uint64_t)cycles * 1000000000u / hz;
  uint32_t per_ns = (uint32_t)(ns / count);
  uint32_t per_cyc = cycles / count;
  if (ns >= 10000000u)
    tprintf ("%s: %lu cycles, %lu ns; total %lu ms\n", what,
             (unsigned long)per_cyc, (unsigned long)per_ns,
             (unsigned long)(ns / 1000000u));
  else
    tprintf ("%s: %lu cycles, %lu ns; total %lu us\n", what,
             (unsigned long)per_cyc, (unsigned long)per_ns,
             (unsigned long)(ns / 1000u));
}
