/*
 * quiet.c - an app with no terminal (/quiet-arm.elf).
 *
 * It never prints, so the OS opens no terminal for it (and mux.py no pane).
 * It maps a private 1 MB buffer at 0x60000000 in its own address space,
 * checks it, writes "done!\n" to /XXX.TXT on the SD card, unmaps it, and
 * exits with 0x700 + its ASID.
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
  uint32_t tag  = 0x77000000u ^ (uint32_t)getpid () ^ asid;

  void* p = mmap ((void*)0x60000000u, 1u << 20, PROT_READ | PROT_WRITE,
                  MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED)
    return -1;

  volatile uint32_t* buf = (volatile uint32_t*)p;
  buf[0]                 = tag;
  buf[262143]            = ~buf[0];
  usleep (20000u);
  int ok = (buf[0] == tag) && (buf[262143] == ~buf[0]);

  /* The OS takes the 11-character 8.3 form: "XXX     TXT". */
  int wr = sys_write_file ("XXX     TXT", "done!\n", 6u);
  munmap (p, 1u << 20);
  return (ok && wr == 0) ? (int)(0x700u + asid) : -2;
}
