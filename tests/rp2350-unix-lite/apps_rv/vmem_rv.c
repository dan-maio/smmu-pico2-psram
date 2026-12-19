/*
 * vmem_rv.c - 16 MB of virtual memory in a loop (/vmem-riscv.elf), RISC-V.
 *
 * Maps 16 MB at 0x60000000 and, until killed, writes and checks 36 pages
 * across it each round (more than the SRAM frames, so pages are swapped).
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
      uint32_t sig = 0x77000000u ^ (asid << 16) ^ (iter << 8) ^ (pid & 0xFFu);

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
      total_bad += bad;

      printf ("VMEM-RV iter=%lu PID=%lu RV32 16MB %s\n", (unsigned long)iter,
              (unsigned long)pid, bad ? "FA" : "OK");

      for (uint32_t s = 0u; s < 3u && !sys_should_stop (); ++s)
        usleep (40000u);
    }

  munmap (p, 16u << 20);
  return (total_bad == 0u) ? (int)(0xD00u + asid) : -3;
}
