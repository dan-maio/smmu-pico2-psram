/*
 * nl.c - nl-arm.elf, nl-riscv.elf: an app on newlib (libc-arm.lib, libc-riscv.lib): stdio with
 * floats, files on the card, strings, stdlib, errno, exit(). Built without
 * libunix (crt0 only). Ends with exit (failed checks).
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_fail;

static void
ck (const char* what, int ok)
{
  printf ("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok)
    s_fail++;
}

static int
cmp_int (const void* a, const void* b)
{
  return *(const int*)a - *(const int*)b;
}

int
main (int argc, char** argv)
{
  (void)argc;
#if defined(__linux__)
  printf ("%s: host libc (Linux)\n", argv[0]);
#elif defined(__riscv)
  printf ("%s: newlib (libc-riscv.lib)\n", argv[0]);
#else
  printf ("%s: newlib (libc-arm.lib)\n", argv[0]);
#endif
  char b[64];
  snprintf (b, sizeof b, "%.3f|%5d|%-3s|%x", 3.14159, 42, "ab", 255u);
  ck ("snprintf float/int/string/hex", strcmp (b, "3.142|   42|ab |ff") == 0);
  ck ("strtod(\"2.5e3\")", strtod ("2.5e3", NULL) == 2500.0);
  ck ("strtol(\"-0x1F\", 0)", strtol ("-0x1F", NULL, 0) == -31);
  int v[5] = { 5, 1, 4, 2, 3 };
  qsort (v, 5, sizeof v[0], cmp_int);
  ck ("qsort", v[0] == 1 && v[2] == 3 && v[4] == 5);
  char* d = strdup ("newlib");
  ck ("strdup (the OS heap) and free", d != NULL && strcmp (d, "newlib") == 0);
  free (d);
  errno   = 0;
  FILE* m = fopen ("NOPE-NL.TXT", "r");
  ck ("fopen of a missing file: NULL, errno ENOENT", m == NULL && errno == ENOENT);
  FILE* f = fopen ("NLTEST.TXT", "w");
  ck ("fopen NLTEST.TXT for writing", f != NULL);
  if (f)
    {
      fprintf (f, "line %d\nvalue %.2f\n", 7, 1.5);
      fclose (f);
    }
  f            = fopen ("NLTEST.TXT", "r");
  char l1[32]  = "", l2[32] = "";
  if (f)
    {
      (void)fgets (l1, sizeof l1, f);
      (void)fgets (l2, sizeof l2, f);
      fclose (f);
    }
  ck ("read back NLTEST.TXT (fgets)", strcmp (l1, "line 7\n") == 0 && strcmp (l2, "value 1.50\n") == 0);
  printf ("%s: %d check(s) failed\n", argv[0], s_fail);
  exit (s_fail); /* newlib's exit: the process ends here */
  return 99;
}
