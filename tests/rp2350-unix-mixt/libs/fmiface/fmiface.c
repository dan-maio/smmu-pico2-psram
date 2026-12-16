/*
 * fmiface.c - FMIF.LIB: what SCL's test programs ("main", FM) define for
 * the fixtures. The fixtures here are SCL's, unchanged; their imports from
 * main come from this library instead (c1, cpp3: fm-iface.h; mylib1,
 * mylib2: AA, BB, s1, f, w). The values are the ones SCL's tests use.
 *
 * The trace calls only count (SCL's print a line each): the test app's
 * output stays short.
 */
#include <stdint.h>
#include "fm-iface.h"

/* fm-iface.h (c1, cpp3) */
uint32_t           fm_var  = 170u;
const struct FmInfo fm_info = { 0xF1u, 7u };

uint32_t
fm_callback (uint32_t x)
{
  return x + 0x100u;
}

uint32_t fm_trace_count; /* trace_event + trace_u32 calls */

void
trace_event (const char* origin, const char* fn, uint32_t arg)
{
  (void)origin;
  (void)fn;
  (void)arg;
  fm_trace_count++;
}

void
trace_u32 (const char* label, uint32_t v)
{
  (void)label;
  (void)v;
  fm_trace_count++;
}

/* mylib1, mylib2 */
unsigned int AA = 5u;
unsigned int BB = 55u;
char*        s1 = "Help....\n";

unsigned int
f (unsigned int x)
{
  return 3u * x;
}

unsigned int
w (unsigned int x)
{
  return AA + x;
}
