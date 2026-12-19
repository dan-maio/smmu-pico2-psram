/*
 * case.c - interactive keyboard app (/case-arm.elf).
 *
 * Opens its own terminal window, reads every key from it with getchar(),
 * flips the case of letters (a-z <-> A-Z) and prints them, until killed.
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

  printf ("[CASE] Type keys (a<->A)\n> ");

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

  return (int)(0x800u + (asid & 0xFFu));
}
