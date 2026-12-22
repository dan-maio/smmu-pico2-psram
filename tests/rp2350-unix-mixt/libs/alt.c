/*
 * alt.c - alt-{arm,riscv}.elf: returns alt_id (), 1 or 2, so its exit code
 * says which library exec linked: alt1 or alt2 (exec -l LIB picks one).
 */
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

int alt_id (void);

int
main (int argc, char** argv)
{
  (void)argc;
  const int id = alt_id ();
  printf ("%s: alt_id = %d\n", argv[0], id);
  return id;
}
