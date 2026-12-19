/*
 * smpapp_rv.c - two threads over 8 MB (/smp-riscv.elf), RISC-V.
 *
 * Maps 8 MB; the main thread writes and checks the lower 4 MB, a worker
 * thread the upper 4 MB, until killed. Natively the two threads may run on
 * both cores; as a guest there are no threads, and the main thread runs
 * alone.
 */
#ifdef __linux__
#include "../../rp2350-unix-mixt/host/unix_host.h"
#else
#include "unix.h"
#endif

static void
log_step (char who, uint32_t iter, uint32_t step)
{
  printf ("[SMP-RV t%c] iter=%lu cpu=%d step=%lu\n", who, (unsigned long)iter,
          sched_getcpu () & 1, (unsigned long)step);
}

static int
worker_fn (void* arg)
{
  uint32_t           seed = (uint32_t)(uintptr_t)arg;
  volatile uint32_t* hi
      = (volatile uint32_t*)((uint8_t*)arg + (4u << 20)); /* upper 4 MB */
  uint32_t           iter = 0u;

  while (!sys_should_stop ())
    {
      uint32_t bad = 0u;
      for (uint32_t s = 0u; s < 4u && !sys_should_stop (); ++s)
        {
          uint32_t idx = s * 16384u;
          uint32_t pat = 0xB1000000u ^ (iter << 12) ^ (seed + s);
          hi[idx]      = pat;
          if (hi[idx] != pat)
            bad++;
          log_step ('1', iter, s);
          usleep (25000u);
        }
      if (bad != 0u)
        return -10;
      iter++;
    }
  return 0;
}

int
main (void)
{
  uint32_t asid = sys_getasid ();
  void*    base = mmap ((void*)0x60000000u, 8u << 20, PROT_READ | PROT_WRITE,
                        MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (base == MAP_FAILED)
    return -1;

  int                tid  = sys_thread_create (worker_fn, base);
  volatile uint32_t* lo   = (volatile uint32_t*)base; /* lower 4 MB */
  uint32_t           iter = 0u;
  uint32_t           bad  = 0u;

  while (!sys_should_stop ())
    {
      for (uint32_t s = 0u; s < 4u && !sys_should_stop (); ++s)
        {
          uint32_t idx = s * 16384u;
          uint32_t pat = 0xA1000000u ^ (iter << 12) ^ (asid + s);
          lo[idx]      = pat;
          if (lo[idx] != pat)
            bad++;
          log_step ('0', iter, s);
          usleep (25000u);
        }
      iter++;
    }

  int wrc = (tid > 0) ? sys_thread_join (tid) : 0;
  int ok  = (bad == 0u && wrc == 0);
  printf ("[SMP-RV] t0+t1 8MB %s\n", ok ? "OK" : "FA");

  munmap (base, 8u << 20);
  return ok ? (int)(0xE00u + asid) : -2;
}
