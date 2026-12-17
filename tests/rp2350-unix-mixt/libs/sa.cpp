/*
 * sa.cpp - sa-arm.elf: a C++ app using two shared C++ libraries,
 * shp (also used by sb) and shq (which uses shp).
 */
#include "check.h"

extern "C" {
uint32_t shp_born (void);
uint32_t shp_bump (void);
void*    shp_make (uint32_t s, int square);
uint32_t shp_value (void* h);
void     shp_free (void* h);
uint32_t shq_born (void);
uint32_t shq_twice_square (uint32_t s);
}

struct AppObj
{
  AppObj () : v (shp_born ()) {} /* the libraries' constructors ran first */
  uint32_t v;
};
static AppObj g_app;

int
main (int argc, char** argv)
{
  (void)argc;
  printf ("%s: shp, shq (shared)\n", argv[0]);
  check ("shp constructors in this process (before the app's)", g_app.v, 1u);
  check ("shq constructors in this process", shq_born (), 10u);
  check ("shp_bump() first call in this process", shp_bump (), 1u);
  check ("shp_bump() second call", shp_bump (), 2u);
  void* h = shp_make (6u, 0);
  check ("shp Shape(6).value() (virtual)", shp_value (h), 18u);
  shp_free (h);
  check ("shq_twice_square(5) (shq -> shp)", shq_twice_square (5u), 50u);
  return check_end (argv[0]);
}
