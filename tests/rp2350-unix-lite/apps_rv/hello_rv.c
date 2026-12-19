/*
 * hello_rv.c - the first RISC-V app (/hello-riscv.elf).
 *
 * Maps 4 MB at 0x60000000 in its own address space, touches 12 pages of it,
 * checks them, prints a status line and writes it to /HELLORV.LOG on the SD
 * card. Natively on the RISC-V root; as a guest on Core 1 of the ARM root.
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

  void* p = mmap ((void*)0x60000000u, 4u << 20, PROT_READ | PROT_WRITE,
                  MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED)
    return -1;

  volatile uint32_t* arr = (volatile uint32_t*)p;
  uint32_t           sig = 0x33000000u | (pid << 16) | (asid & 0xFFFFu);

  /* Touch 12 pages across 4 MB (320 KB apart). */
  for (uint32_t i = 0u; i < 12u; ++i)
    {
      uint32_t idx = i * (320u * 256u);
      arr[idx]     = sig ^ i;
      arr[idx + 7] = ~(sig ^ i);
    }

  usleep (15000u);

  uint32_t bad = 0u;
  for (uint32_t i = 0u; i < 12u; ++i)
    {
      uint32_t idx = i * (320u * 256u);
      if (arr[idx] != (sig ^ i) || arr[idx + 7] != ~(sig ^ i))
        bad++;
    }

  char msg[48];
  int  n = snprintf (msg, sizeof msg, "HELLO-RV PID=%lu RV32 ASID=%lu %s\n",
                     (unsigned long)pid, (unsigned long)asid, bad ? "FA" : "OK");
  printf ("%s", msg);
  (void)sys_write_file ("HELLORV LOG", msg, (uint32_t)n); /* 8.3: HELLORV.LOG */
  munmap (p, 4u << 20);
  return (bad == 0u) ? (int)(0x900u + asid) : -2;
}
