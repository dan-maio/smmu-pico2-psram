/*
 * main.cpp - bigcpp: a realistic C++ app for code that runs from flash,
 * big data in VMEM and shared libraries loaded from the SD card at exec
 * (bcsha, bclz, bcmath). Four parts, each timed:
 *
 *   interp   a small interpreter running four scripts
 *   data     2 MB of records in VMEM: scan, hash-map totals, external sort
 *   text     256 KB of text in VMEM: word count, LZ pack / unpack, SHA-256
 *   num      FFT and linear systems
 *
 * Exit code: the number of failed checks. The times (CPU cycles) also go
 * to the file BCARM.TXT / BCRV.TXT (BCHOST.TXT on Linux): one line,
 *   checks failed interp data text num total
 */
#include "bigcpp.h"

/* 16 KB of stack; 64 KB of heap to start with: it grows from the SRAM pool
 * as the interpreter and the sort need it. */
UNIX_APP_NEEDS (.stack = 16384, .heap = 65536);

int
check (const char* what, uint32_t got, uint32_t want, unsigned* checks)
{
  (*checks)++;
  if (got == want)
    return 0;
  printf ("  FAIL %s: got %lu (0x%08lx), want %lu\n", what, (unsigned long)got, (unsigned long)got,
          (unsigned long)want);
  return 1;
}

int
main (int argc, char** argv)
{
  (void)argc;
  static const struct
  {
    const char* name;
    int (*run) (unsigned*);
  } kParts[] = { { "interp", part_interp }, { "data", part_data }, { "text", part_text }, { "num", part_num } };
  uint32_t cyc[4];
  unsigned checks = 0;
  int      bad    = 0;
  printf ("%s: interpreter, VMEM data, text, numbers (libraries bcsha, bclz, bcmath)\n", argv[0]);
  const uint32_t t0 = sys_cycles ();
  for (unsigned k = 0; k < 4; ++k)
    {
      const unsigned c0 = checks;
      const uint32_t s  = sys_cycles ();
      const int      b  = kParts[k].run (&checks);
      cyc[k]            = sys_cycles () - s;
      bad += b;
      printf ("  %-6s %u checks, %d failed, %lu kcycles\n", kParts[k].name, checks - c0, b,
              (unsigned long)(cyc[k] / 1000u));
    }
  const uint32_t total = sys_cycles () - t0;
  char           line[96];
  const int      n = snprintf (line, sizeof line, "%u %d %lu %lu %lu %lu %lu\n", checks, bad,
                               (unsigned long)cyc[0], (unsigned long)cyc[1], (unsigned long)cyc[2],
                               (unsigned long)cyc[3], (unsigned long)total);
#if defined(__linux__)
  const char* file = "BCHOST.TXT";
#elif defined(__riscv)
  const char* file = "BCRV.TXT";
#else
  const char* file = "BCARM.TXT";
#endif
  sys_write_file (file, line, uint32_t (n));
  printf ("BIGCPP: %u checks, %d failed\n", checks, bad);
  return bad;
}
