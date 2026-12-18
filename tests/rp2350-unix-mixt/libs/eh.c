/*
 * eh.c - eh-cppeh-ehx-arm.elf, eh-cppeh-ehx-riscv.elf: an exception
 * thrown in cppeh and caught in ehx; RTTI (dynamic_cast) in a library.
 *
 * Two more modes end the app the hard way, without its destructors, so the
 * frame tables its modules registered (RISC-V: crtbegin) are left for the
 * OS or the guest supervisor to drop (the boot self-test runs the app
 * normally again afterwards, in the same slot):
 *   exec eh-cppeh-ehx-ISA.elf uncaught   cppeh's throw reaches this C code,
 *                                        which has no handler: terminate
 *   exec eh-cppeh-ehx-ISA.elf oom        new (std::nothrow) until null
 *                                        (1 check), then a plain new until
 *                                        the runtime ends the app
 * Both end with exit -1.
 */
#include "check.h"

int      eh_selftest (int x);
int      eh_dyncast (int x);
int      eh_throw (int x);
uint32_t ehx_catch_cross (uint32_t x);
uint32_t ehx_nothrow_full (uint32_t cap);
void     ehx_new_forever (void);

int
main (int argc, char** argv)
{
  if (argc > 1 && strcmp (argv[1], "uncaught") == 0)
    {
      printf ("%s: an uncaught exception (cppeh throws, nobody catches)\n", argv[0]);
      eh_throw (1);
      return 99; /* not reached */
    }
  if (argc > 1 && strcmp (argv[1], "oom") == 0)
    {
      /* A guest's heap is fixed (8 KB); a native one grows from the pool
       * (and the PSRAM heap area on the ARM root): the cap only bounds a
       * failure to return null. */
      const uint32_t n = ehx_nothrow_full (4096u);
      printf ("%s: new (std::nothrow): %u KB, then null\n", argv[0], (unsigned)n);
      check ("ehx new (std::nothrow) returns null when the heap is full", n > 0u && n < 4096u, 1u);
      ehx_new_forever ();
      return 98; /* not reached */
    }
  printf ("%s: cppeh, ehx\n", argv[0]);
  check ("cppeh eh_selftest(1) (throw, catch in one library)", (uint32_t)eh_selftest (1), 98u);
  check ("cppeh eh_dyncast(0) (dynamic_cast)", (uint32_t)eh_dyncast (0), 2u);
  check ("ehx ehx_catch_cross(1) (cppeh throws, ehx catches)", ehx_catch_cross (1u), 1007u);
  return check_end (argv[0]);
}
