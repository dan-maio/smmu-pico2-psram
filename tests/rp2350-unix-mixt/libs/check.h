/*
 * check.h - the library test apps' check helper. Each test app returns
 * its number of failed checks (0 = all pass). The older ones list the
 * libraries they use in their name, for the reader: exec finds the
 * libraries from the symbols.
 *
 * The expected values follow from the fixture sources (SCL's, unchanged),
 * in each app's call order: the calls change the libraries' state. They
 * were checked by building the same sources for the PC and running them.
 */
#ifndef LIBS_CHECK_H_
#define LIBS_CHECK_H_

#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif
#include <stdint.h>

static int s_fail;

static void
check (const char* what, uint32_t got, uint32_t want)
{
  printf ("  [%s] %s = %u (want %u)\n", got == want ? "PASS" : "FAIL", what,
          (unsigned)got, (unsigned)want);
  if (got != want)
    s_fail++;
}

static int
check_end (const char* app)
{
  printf ("%s: %d check(s) failed\n", app, s_fail);
  return s_fail;
}

#endif /* LIBS_CHECK_H_ */
