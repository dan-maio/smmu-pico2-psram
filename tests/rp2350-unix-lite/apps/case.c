/*
 * case.c - Interactive keyboard swap-case PIC userland app (/CASE.BIN).
 *
 * Opens its own dynamic terminal window, reads every keypress from its own
 * PTY via sys->getc(), flips ASCII letter case (a-z -> A-Z, A-Z -> a-z),
 * and prints the swapped character live into its window until killed!
 *
 * Pure zero-relocation Cortex-M33 PIC (stack-only strings, zero libc).
 */

#include "../unix_abi.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  UPIC_MAGIC,
  16u,
  0u,
  8u
};

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  (void)arg;
  uint32_t asid = sys->getasid ();

  /* Print banner (stack-only PIC): "[CASE] Type keys (a<->A). Ctrl-W/click switches window.\n> " */
  char b[64];
  b[0]  = '['; b[1]  = 'C'; b[2]  = 'A'; b[3]  = 'S'; b[4]  = 'E'; b[5]  = ']';
  b[6]  = ' '; b[7]  = 'T'; b[8]  = 'y'; b[9]  = 'p'; b[10] = 'e'; b[11] = ' ';
  b[12] = 'k'; b[13] = 'e'; b[14] = 'y'; b[15] = 's'; b[16] = ' '; b[17] = '(';
  b[18] = 'a'; b[19] = '<'; b[20] = '-'; b[21] = '>'; b[22] = 'A'; b[23] = ')';
  b[24] = '\n'; b[25] = '>'; b[26] = ' '; b[27] = '\0';
  sys->puts (b);

  uint32_t count = 0u;
  while (!sys->should_stop ())
    {
      int ch = sys->getc ();
      if (ch < 0)
        break; /* killed cleanly */

      char out[4];
      if (ch == '\r' || ch == '\n')
        {
          out[0] = '\n'; out[1] = '>'; out[2] = ' '; out[3] = '\0';
          sys->puts (out);
        }
      else if (ch == 0x08 || ch == 0x7F)
        {
          /* Backspace: move left, space, move left */
          out[0] = '\x08'; out[1] = ' '; out[2] = '\x08'; out[3] = '\0';
          sys->puts (out);
        }
      else
        {
          if (ch >= 'a' && ch <= 'z')
            ch = ch - 'a' + 'A';
          else if (ch >= 'A' && ch <= 'Z')
            ch = ch - 'A' + 'a';
          if (ch >= 0x20 && ch < 0x7F)
            {
              out[0] = (char)ch;
              out[1] = '\0';
              sys->puts (out);
              count++;
            }
        }
    }

  return (int)(0x800u + (asid & 0xFFu));
}
