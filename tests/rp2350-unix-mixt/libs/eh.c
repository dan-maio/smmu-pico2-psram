/*
 * eh.c - eh-cppeh-ehx-arm.elf: an exception thrown in cppeh and caught in
 * ehx; RTTI (dynamic_cast) in a library. ARM only.
 */
#include "check.h"

int      eh_selftest (int x);
int      eh_dyncast (int x);
uint32_t ehx_catch_cross (uint32_t x);

int
main (int argc, char** argv)
{
  (void)argc;
  printf ("%s: cppeh, ehx\n", argv[0]);
  check ("cppeh eh_selftest(1) (throw, catch in one library)", (uint32_t)eh_selftest (1), 98u);
  check ("cppeh eh_dyncast(0) (dynamic_cast)", (uint32_t)eh_dyncast (0), 2u);
  check ("ehx ehx_catch_cross(1) (cppeh throws, ehx catches)", ehx_catch_cross (1u), 1007u);
  return check_end (argv[0]);
}
