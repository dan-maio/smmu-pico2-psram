/*
 * sb.cpp - sb-arm.elf: a C++ app using the shared C++ library shp
 * (also used by sa) and the shared C library shc.
 */
#include "check.h"

extern "C" {
uint32_t shp_born (void);
uint32_t shp_bump (void);
void*    shp_make (uint32_t s, int square);
uint32_t shp_value (void* h);
void     shp_free (void* h);
uint32_t shc_sum (uint32_t a, uint32_t b);
uint32_t shc_bump (void);
}

int
main (int argc, char** argv)
{
  (void)argc;
  printf ("%s: shp, shc (shared)\n", argv[0]);
  check ("shp constructors in this process", shp_born (), 1u);
  check ("shp_bump() first call in this process", shp_bump (), 1u);
  void* h = shp_make (4u, 1);
  check ("shp Square(4).value() (virtual)", shp_value (h), 16u);
  shp_free (h);
  check ("shc_sum(1, 2) (its global is 7 at the start)", shc_sum (1u, 2u), 10u);
  check ("shc_bump()", shc_bump (), 8u);
  return check_end (argv[0]);
}
