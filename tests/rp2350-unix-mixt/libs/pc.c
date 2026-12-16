/*
 * pc.c - pc-prov-cons-{arm,riscv}.elf: cons imports from prov, a library
 * that the app does not name in its code.
 */
#include "check.h"

unsigned int cons_call (unsigned int x);

int
main (int argc, char** argv)
{
  (void)argc;
  printf ("%s: prov, cons\n", argv[0]);
  check ("cons cons_call(5) = prov prov_value(5)+1", cons_call (5u), 106u);
  return check_end (argv[0]);
}
