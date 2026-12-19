/*
 * case_rv.c - keyboard echo with swapped case (/case-riscv.elf), RISC-V.
 *
 * Reads keys from its own window and prints them with the case swapped,
 * until killed. Shows that a RISC-V app gets keyboard input, natively and
 * as a guest.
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

  printf ("[CASE-RV] Type keys (a<->A)\n> ");

  while (!sys_should_stop ())
    {
      int ch = getchar ();
      if (ch == EOF)
        break; /* killed */
      if (ch == '\r' || ch == '\n')
        printf ("\n> ");
      else if (ch == 0x08 || ch == 0x7F)
        printf ("\b \b"); /* backspace: left, space, left */
      else
        {
          if (ch >= 'a' && ch <= 'z')
            ch = ch - 'a' + 'A';
          else if (ch >= 'A' && ch <= 'Z')
            ch = ch - 'A' + 'a';
          if (ch >= 0x20 && ch < 0x7F)
            putchar (ch);
        }
    }

  return (int)(0xC00u + (asid & 0xFFu));
}
