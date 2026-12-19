/*
 * vmem.c - virtual-memory app (/vmem-arm.elf), runs until killed.
 *
 * Maps a private 16 MB region at 0x60000000 (the same address as HELLO and
 * SMPAPP, in its own address space), then, in a loop:
 *   - writes and checks 36 pages 384 KB apart (144 KB, more than the 128 KB
 *     SRAM pool: pages go to the swap and come back on every pass);
 *   - allocates 16 KB with sys_vmalloc and frees it;
 *   - prints "VMEM iter=... PID=... CPU=... ASID=... 16MB OK".
 */
#ifdef __linux__
#include "../../rp2350-unix-mixt/host/unix_host.h"
#else
#include "unix.h"
#endif

int
main (void)
{
  uint32_t pid  = (uint32_t)getpid ();
  uint32_t asid = sys_getasid ();

  void* p = mmap ((void*)0x60000000u, 16u << 20, PROT_READ | PROT_WRITE,
                  MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED)
    return -1;

  volatile uint32_t* arr       = (volatile uint32_t*)p;
  uint32_t           total_bad = 0u;

  for (uint32_t iter = 0u; !sys_should_stop (); ++iter)
    {
      uint32_t sig = 0x55000000u ^ (asid << 16) ^ (iter << 8) ^ (pid & 0xFFu);

      for (uint32_t i = 0u; i < 36u; ++i)
        {
          uint32_t idx  = i * (384u * 256u);
          arr[idx]      = sig + i;
          arr[idx + 15] = ~(sig + i);
        }

      usleep (15000u);

      uint32_t bad = 0u;
      for (uint32_t i = 0u; i < 36u; ++i)
        {
          uint32_t idx = i * (384u * 256u);
          if (arr[idx] != (sig + i) || arr[idx + 15] != ~(sig + i))
            bad++;
        }

      /* The process's own vmalloc / vfree (placed with a guard page). */
      uint32_t* tmp = (uint32_t*)sys_vmalloc (16384u);
      if (!tmp)
        bad++;
      else
        {
          volatile uint32_t* vt = tmp;
          vt[0]                 = 0xDEADBEEFu ^ pid ^ iter;
          vt[4095]              = 0xCAFEBABEu ^ asid ^ iter;
          if (vt[0] != (0xDEADBEEFu ^ pid ^ iter)
              || vt[4095] != (0xCAFEBABEu ^ asid ^ iter))
            bad++;
          sys_vfree (tmp);
        }

      total_bad += bad;
      printf ("VMEM iter=%lu PID=%lu CPU=%d ASID=%lu 16MB %s\n",
              (unsigned long)iter, (unsigned long)pid, sched_getcpu () & 1,
              (unsigned long)asid, bad ? "FA" : "OK");

      /* A short pause, still answering kill / Ctrl-C. */
      for (uint32_t s = 0u; s < 3u && !sys_should_stop (); ++s)
        usleep (40000u);
    }

  munmap (p, 16u << 20);
  return (total_bad == 0u) ? (int)(0x200u + asid) : -3;
}
