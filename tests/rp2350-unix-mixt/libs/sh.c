/*
 * sh.c - sh-cppsh-arm.elf: a C++ library with a constructor, a vtable and
 * new/delete from the OS. ARM only.
 */
#include "check.h"

void*    cppsh_make (uint32_t seed);
uint32_t cppsh_compute (void* w, uint32_t x);
uint32_t cppsh_instances (void);
void     cppsh_free (void* w);

int
main (int argc, char** argv)
{
  (void)argc;
  printf ("%s: cppsh\n", argv[0]);
  check ("cppsh cppsh_instances() (its constructor ran)", cppsh_instances (), 1000u);
  void* w = cppsh_make (5u);
  check ("cppsh cppsh_compute(make(5), 2) = 5 + 2*17 (vtable)", w ? cppsh_compute (w, 2u) : 0u, 39u);
  check ("cppsh cppsh_instances() after make", cppsh_instances (), 1001u);
  cppsh_free (w);
  return check_end (argv[0]);
}
