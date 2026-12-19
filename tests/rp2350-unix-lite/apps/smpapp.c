/*
 * smpapp.c - two-thread app (/smp-arm.elf), runs until killed.
 *
 * Its two threads run unpinned on both cores, in one private 8 MB region of
 * its address space (0x60000000):
 *   - the main thread (t0) writes and checks the lower 4 MB (pages 0..7);
 *   - a second thread (t1) does the same with the upper 4 MB (pages 8..15).
 * Both print their loop count, CPU and step.
 */
#ifdef __linux__
#include "../../rp2350-unix-mixt/host/unix_host.h"
#else
#include "unix.h"
#endif

static void
emit_step (char tid, uint32_t iter, uint32_t step)
{
  printf ("[SMPAPP t%c] iter=%lu cpu=%d step=%lu\n", tid, (unsigned long)iter,
          sched_getcpu () & 1, (unsigned long)step);
}

static void
emit_iter_done (char tid, uint32_t iter, uint32_t bad)
{
  printf ("[SMPAPP t%c] iter=%lu 4MB %s\n", tid, (unsigned long)iter,
          bad ? "FA" : "OK");
}

/* Writes and checks pages first..first+7 until the process is stopped. */
static int
half_loop (char tid, uint32_t first, uint32_t tag, volatile uint32_t* arr)
{
  uint32_t           asid      = sys_getasid ();
  uint32_t           total_bad = 0u;

  for (uint32_t iter = 0u; !sys_should_stop (); ++iter)
    {
      uint32_t sig = tag | (asid << 16) | (((uint32_t)getpid () + iter) & 0xFFFFu);
      for (uint32_t round = 0u; round < 4u && !sys_should_stop (); ++round)
        {
          emit_step (tid, iter, round);
          for (uint32_t k = 0u; k < 2u; ++k)
            {
              uint32_t page = first + round * 2u + k;
              uint32_t idx  = page * (512u * 256u); /* 512 KB stride */
              arr[idx]      = sig ^ page;
              arr[idx + 3]  = ~(sig ^ page);
            }
          for (volatile uint32_t spin = 0u; spin < 100000u; ++spin)
            {
            }
          usleep (20000u);
        }
      if (sys_should_stop ())
        break;

      uint32_t bad = 0u;
      for (uint32_t page = first; page < first + 8u; ++page)
        {
          uint32_t idx = page * (512u * 256u);
          if (arr[idx] != (sig ^ page) || arr[idx + 3] != ~(sig ^ page))
            bad++;
        }
      total_bad += bad;
      emit_iter_done (tid, iter, bad);
      usleep (40000u);
    }
  return (int)total_bad;
}

/* The second thread (t1): the upper half. */
static int
worker (void* arg)
{
  return (half_loop ('1', 8u, 0xBB000000u, (volatile uint32_t*)arg) == 0) ? 0 : -10;
}

int
main (void)
{
  uint32_t asid = sys_getasid ();

  void* p = mmap ((void*)0x60000000u, 8u << 20, PROT_READ | PROT_WRITE,
                  MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED)
    return -1;

  printf ("[SMPAPP] pid=%d asid=%lu cpu=%d 8MB\n", getpid (),
          (unsigned long)asid, sched_getcpu () & 1);

  /* A second thread, unpinned, in the same 8 MB of the same address space. */
  int tid = sys_thread_create (worker, (void*)p);
  if (tid < 0)
    {
      munmap (p, 8u << 20);
      return -2;
    }

  uint32_t total_bad
      = (uint32_t)half_loop ('0', 0u, 0xAA000000u, (volatile uint32_t*)p);

  if (sys_thread_join (tid) != 0)
    total_bad++;

  printf ("[SMPAPP] t0+t1 8MB %s\n", total_bad ? "FA" : "OK");

  munmap (p, 8u << 20);
  return (total_bad == 0u) ? (int)(0x400u + asid) : -3;
}
