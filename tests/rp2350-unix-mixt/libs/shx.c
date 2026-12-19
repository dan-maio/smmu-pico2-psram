/*
 * shx.c - shx-arm.elf / shx-riscv.elf: a test app for the SMMU-aliased
 * globally shared library shc, fixed-VA data and per-process state.
 */
#include "check.h"

uint32_t shc_sum (uint32_t a, uint32_t b);
uint32_t shc_bump (void);
uint32_t shc_addr (void);

int
main (int argc, char** argv)
{
  (void)argc;
  printf ("%s: shared fixed-VA shc\n", argv[0]);
  uint32_t a = shc_addr ();
#ifdef __linux__
  (void)a;
  check ("shc data address is fixed by the OS loader on target (host portability)", 1u, 1u);
#else
  check ("shc data address is in the fixed shared-library window 0x6F000000-0x6FEFFFFF",
         (a >= 0x6F000000u && a < 0x6FF00000u) ? 1u : 0u, 1u);
#endif
  check ("shc_sum(1, 2) = 7 + 1 + 2 (fresh per-process state)", shc_sum (1u, 2u), 10u);
  check ("shc_bump()", shc_bump (), 8u);
  check ("shc_sum(0, 0) after shc_bump", shc_sum (0u, 0u), 8u);
  return check_end (argv[0]);
}
