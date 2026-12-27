/*
 * cppeh.cpp - an .ELF app with C++ exceptions and RTTI
 * (docs/cpp_apps_design.md, step 2). The unwinder, the personality
 * routine and the __cxa_* functions are in the OS or the guest supervisor;
 * the app carries only its unwind tables (ARM: .ARM.exidx, .ARM.extab,
 * which the loader registers; RISC-V: .eh_frame, registered by crtbegin).
 *
 *   - throw / catch of an int and of a class (by reference);
 *   - destructors of local objects run while unwinding;
 *   - rethrow (throw;) and catch (...);
 *   - an exception from a constructor inside new: the memory is freed;
 *   - a class derived from std::exception, what();
 *   - RTTI: dynamic_cast (good and bad), typeid ==.
 *
 * Returns 0 if every check passes, else the number of failed checks.
 */
#include <exception>
#include <typeinfo>
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

static int s_fail;
static int s_alive; /* objects constructed and not yet destroyed */

static void
check (bool ok, const char* what, uint32_t got)
{
  printf ("%s%lu\n", what, (unsigned long)got);
  if (!ok)
    {
      printf ("  ^ FAIL\n");
      s_fail++;
    }
}

struct guard /* counts its lifetime: unwinding must destroy it */
{
  guard () { s_alive++; }
  ~guard () { s_alive--; }
};

struct my_error : std::exception
{
  int code;
  explicit my_error (int c) : code (c) {}
  const char* what () const noexcept override { return "my_error"; }
};

struct base
{
  virtual ~base () {}
};
struct derived : base
{
  int v = 7;
};
struct other : base
{
};

struct throws_in_ctor
{
  guard g;
  throws_in_ctor () { throw 99; }
};

__attribute__ ((noinline)) static int
deep (int n)
{
  guard g; /* one per level */
  if (n == 0)
    throw my_error (42);
  return deep (n - 1) + 1;
}

__attribute__ ((noinline)) static void
rethrower ()
{
  try
    {
      throw 5;
    }
  catch (int&)
    {
      throw; /* the same exception, further up */
    }
}

int
main (int argc, char**)
{
  printf ("cppeh: C++ exceptions and RTTI in an .ELF app\n");

  int got = 0;
  try
    {
      if (argc >= 1) /* always: the compiler cannot drop the throw */
        throw 17;
    }
  catch (int v)
    {
      got = v;
    }
  check (got == 17, "throw/catch int: value = ", got);

  int code = 0;
  try
    {
      deep (5);
    }
  catch (const my_error& e)
    {
      code = e.code;
    }
  check (code == 42, "throw through 6 frames, catch class: code = ", code);
  check (s_alive == 0, "destructors ran while unwinding: alive = ", s_alive);

  int re = 0;
  try
    {
      rethrower ();
    }
  catch (int v)
    {
      re = v;
    }
  check (re == 5, "rethrow: value = ", re);

  bool any = false;
  try
    {
      throw 3.5f;
    }
  catch (...)
    {
      any = true;
    }
  check (any, "catch (...): caught = ", any);

  int ctor = 0;
  try
    {
      throws_in_ctor* p = new throws_in_ctor;
      delete p;
    }
  catch (int v)
    {
      ctor = v;
    }
  check (ctor == 99 && s_alive == 0, "exception in a constructor under new: value = ", ctor);

  const char* w = "";
  try
    {
      throw my_error (1);
    }
  catch (const std::exception& e)
    {
      w = e.what ();
    }
  check (w[0] == 'm' && w[2] == '_', "catch as std::exception, what() starts with m_: ", w[0] == 'm');

  derived d;
  base*   b  = &d;
  derived* dp = dynamic_cast<derived*> (b);
  other*   op = dynamic_cast<other*> (b);
  check (dp && dp->v == 7 && op == nullptr, "dynamic_cast good/bad: 1 = ", dp && !op);
  check (typeid (*b) == typeid (derived) && typeid (*b) != typeid (other),
         "typeid of the dynamic type: 1 = ", typeid (*b) == typeid (derived));

  printf ("cppeh: failed checks = %d\n", s_fail);
  return s_fail;
}
