/*
 * shp.cpp - shp-arm.lib: a shared C++ library (L1), used by two apps
 * (sa-arm.elf, sb-arm.elf) and by shq-arm.lib. A global
 * object with a constructor, a class with virtual functions, new/delete
 * from the OS. Its globals are per process: every process sees them as
 * they were at its start (the slot's copy is reset at each start).
 */
#include <stdint.h>

namespace
{
uint32_t g_born;  /* constructors run in this process */
uint32_t g_bumps; /* shp_bump() calls in this process */

struct Born
{
  Born () { g_born++; }
};
Born g_b;

struct Shape
{
  explicit Shape (uint32_t s) : s_ (s) {}
  virtual ~Shape () {}
  virtual uint32_t value () const { return s_ * 3u; }
  uint32_t         s_;
};
struct Square : Shape
{
  explicit Square (uint32_t s) : Shape (s) {}
  uint32_t value () const override { return s_ * s_; }
};
} // namespace

extern "C" {
uint32_t shp_born (void) { return g_born; }
uint32_t shp_bump (void) { return ++g_bumps; }
void*    shp_make (uint32_t s, int square)
{
  return square ? static_cast<Shape*> (new Square (s)) : new Shape (s);
}
uint32_t shp_value (void* h) { return static_cast<Shape*> (h)->value (); }
void     shp_free (void* h) { delete static_cast<Shape*> (h); }
}
