/*
 * cb.c - cb-{arm,riscv}.elf: the library cbk imports from this
 * app (app_cb, app_tag), so it is linked with it; shc stays shared.
 */
#include "check.h"

uint32_t app_tag = 100u;
uint32_t app_cb (uint32_t x) { return x * 2u; }

uint32_t        cbk_call (uint32_t x);
extern uint32_t cbk_calls;
uint32_t        shc_sum (uint32_t a, uint32_t b);

int
main (int argc, char** argv)
{
  (void)argc;
  printf ("%s: cbk (imports from the app), shc (shared)\n", argv[0]);
  check ("cbk_call(5) = app_cb(5) + app_tag + shc_sum(1, 2)", cbk_call (5u), 120u);
  app_tag = 200u;
  check ("cbk_call(1) after app_tag = 200", cbk_call (1u), 212u);
  check ("cbk_calls (the library's global)", cbk_calls, 2u);
  check ("shc_sum(0, 0) from the app", shc_sum (0u, 0u), 7u);
  return check_end (argv[0]);
}
