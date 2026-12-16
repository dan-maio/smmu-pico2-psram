/*
 * cppdemo.cpp - an .ELF app (docs/cpp_apps_design.md, step 1): C++ with
 * what a flat .BIN cannot have. Built with -r into CPPDEMO.ELF; the OS
 * loader places it in the slot and links its imports (new, delete,
 * __aeabi_atexit, __cxa_guard_*, ...) against the OS.
 *
 *   - a global object with a constructor and a destructor;
 *   - global variables: .data (initialised) and .bss (zero);
 *   - virtual functions (an abstract class, three shapes);
 *   - new / delete, new[] / delete[] (the process heap in the slot);
 *   - a function-local static (its guard: __cxa_guard_acquire/release);
 *   - sys kept in a global, so any function can print.
 *
 * Returns 0 if every check passes, else the number of failed checks.
 */
#include "unix_abi.h"

static const unix_api_t* g_sys; /* set first thing in app_entry */

/* A global object: its constructor runs before app_entry (.init_array),
 * its destructor after app_entry returns (registered with __aeabi_atexit). */
struct tracer
{
  int value;
  tracer () : value (42) {}
  ~tracer ()
  {
    if (g_sys)
      g_sys->puts ("cppdemo: global destructor ran\n");
  }
};
static tracer g_tracer;

static int g_table[4] = { 10, 20, 30, 40 }; /* .data */
static int g_zero[8];                        /* .bss */

/* Virtual functions: the vtables are relocated by the loader. */
struct shape
{
  virtual ~shape () {}
  virtual int area () const = 0;
  virtual const char* name () const = 0;
};
struct square : shape
{
  int s;
  explicit square (int x) : s (x) {}
  int area () const override { return s * s; }
  const char* name () const override { return "square"; }
};
struct rect : shape
{
  int w, h;
  rect (int a, int b) : w (a), h (b) {}
  int area () const override { return w * h; }
  const char* name () const override { return "rect"; }
};
struct tri : shape
{
  int b, h;
  tri (int a, int c) : b (a), h (c) {}
  int area () const override { return b * h / 2; }
  const char* name () const override { return "tri"; }
};

/* A function-local static: constructed on first call, under a guard. */
static int
next_id ()
{
  static tracer counter; /* value starts at 42 */
  return counter.value++;
}

static int s_fail;
static void
check (bool ok, const char* what, uint32_t got)
{
  g_sys->put_dec (what, got);
  if (!ok)
    {
      g_sys->puts ("  ^ FAIL\n");
      s_fail++;
    }
}

extern "C" __attribute__ ((section (".text.app_entry"), used)) int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  (void) arg;
  g_sys = sys;
  sys->puts ("cppdemo: C++ .ELF app\n");

  check (g_tracer.value == 42, "global constructor: value = ", g_tracer.value);
  check (g_table[2] == 30, ".data: g_table[2] = ", g_table[2]);
  g_zero[3] += 7;
  check (g_zero[3] == 7 && g_zero[0] == 0, ".bss: g_zero[3] = ", g_zero[3]);

  /* new + virtual calls through base pointers */
  shape* shapes[3] = { new square (4), new rect (3, 5), new tri (6, 4) };
  int total = 0;
  for (shape* s : shapes)
    {
      sys->puts (s->name ());
      sys->put_dec (" area = ", s->area ());
      total += s->area ();
    }
  check (total == 16 + 15 + 12, "virtual: total area = ", total);
  for (shape* s : shapes)
    delete s; /* virtual destructor, then operator delete */

  /* new[] / delete[] */
  int* v = new int[100];
  int sum = 0;
  for (int i = 0; i < 100; ++i)
    v[i] = i;
  for (int i = 0; i < 100; ++i)
    sum += v[i];
  delete[] v;
  check (sum == 4950, "new[]: sum 0..99 = ", sum);

  /* delete gives the memory back: 100 x 4 KB = 400 KB through a heap of
   * about 23 KB works only if each block is reused. */
  int rounds = 0;
  for (int r = 0; r < 100; ++r)
    {
      int* big = new int[1024];
      big[1023] = r;
      rounds += (big[1023] == r);
      delete[] big;
    }
  check (rounds == 100, "heap reuse: 4 KB new[]/delete[] rounds = ", rounds);

  int id0 = next_id ();
  int id1 = next_id ();
  check (id0 == 42 && id1 == 43, "function-local static: second id = ", id1);

  sys->put_dec ("cppdemo: failed checks = ", s_fail);
  return s_fail;
}
