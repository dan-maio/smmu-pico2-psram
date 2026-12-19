/*
 * calc.c - a standalone app (not built into the OS), compiled on the PC and
 *          copied to the SD card (./shell.sh --push calc-arm.elf), then run with
 *          exec calc-arm.elf or spawn calc-arm.elf vmem-arm.elf.
 *
 * Maps a private 8 MB float array at 0x60000000 in its own address space,
 * does a float sum on the hardware FPU over 16 pages, writes /CALC.LOG to
 * the SD card, unmaps it and returns 0x300 + its ASID when the sum is right.
 */
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

int
main (void)
{
  uint32_t asid = sys_getasid ();

  float* a = (float*)mmap ((void*)0x60000000u, 8u << 20, PROT_READ | PROT_WRITE,
                           MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (a == MAP_FAILED)
    return -1;

  /* A float sum across 16 pages (512 KB apart = 8 MB). */
  float sum = 0.0f;
  for (uint32_t i = 0u; i < 16u; ++i)
    {
      uint32_t idx = i * (512u * 256u); /* 512 KB in floats */
      a[idx]       = (float)(i + 1u) * 2.5f;
      sum += a[idx];
    }

  sched_yield ();

  /* 2.5 * (1 + 2 + ... + 16) = 2.5 * 136 = 340 exactly. */
  int isum = (int)(sum + 0.5f);
  int ok   = (isum == 340);

  char msg[44];
  int  n = snprintf (msg, sizeof msg, "CALC PID=%d CPU=%d ASID=%lu SUM=%03d %s\n",
                     getpid () % 10, sched_getcpu () & 1,
                     (unsigned long)(asid % 10u), isum, ok ? "OK" : "FA");
  printf ("%s", msg);
  (void)sys_write_file ("CALC    LOG", msg, (uint32_t)n); /* 8.3: CALC.LOG */
  munmap (a, 8u << 20);
  return ok ? (int)(0x300u + asid) : -2;
}
