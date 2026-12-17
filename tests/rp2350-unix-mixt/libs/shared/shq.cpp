/*
 * shq.cpp - shq-arm.lib: a second shared C++ library (L2), which imports
 * from shp-arm.lib (a library using another, both shared).
 */
#include <stdint.h>

extern "C" {
void*    shp_make (uint32_t s, int square);
uint32_t shp_value (void* h);
void     shp_free (void* h);
}

namespace
{
uint32_t g_born;
struct Born
{
  Born () { g_born += 10u; }
};
Born g_b;
} // namespace

extern "C" {
uint32_t shq_born (void) { return g_born; }
/* 2 x the value of a square of side s, made by shp. */
uint32_t
shq_twice_square (uint32_t s)
{
  void*    h = shp_make (s, 1);
  uint32_t v = shp_value (h);
  shp_free (h);
  return 2u * v;
}
}
