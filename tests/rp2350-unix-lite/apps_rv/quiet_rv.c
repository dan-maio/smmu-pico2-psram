/*
 * quiet_rv.c - a headless RISC-V app (/quiet-riscv.elf).
 *
 * Prints nothing (so no window opens for it in --mux): maps 1 MB, checks
 * two words of it and writes "done!" to /XXX.TXT.
 */
#ifdef __linux__
#include "../../rp2350-unix-mixt/host/unix_host.h"
#else
#include "unix.h"
#endif

int
main (void)
{
  uint32_t asid = sys_getasid ();

  void* p = mmap ((void*)0x60000000u, 1u << 20, PROT_READ | PROT_WRITE,
                  MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED)
    return -1;

  volatile uint32_t* buf = (volatile uint32_t*)p;
  buf[0]                 = 0x77000000u ^ asid;
  buf[262143]            = ~buf[0];
  usleep (20000u);
  int ok = (buf[0] == (0x77000000u ^ asid)) && (buf[262143] == ~buf[0]);

  int wr = sys_write_file ("XXX     TXT", "done!\n", 6u); /* 8.3: XXX.TXT */
  munmap (p, 1u << 20);
  return (ok && wr == 0) ? (int)(0x700u + asid) : -2;
}
