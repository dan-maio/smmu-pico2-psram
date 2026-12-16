/*
 * case_rv.c - Interactive Hazard3 RISC-V swap-case keyboard app (/CASE-RV.BIN).
 *
 * Opens its own dynamic mux.py window, reads keypresses routed to its window
 * via sys->getc(), flips ASCII case (a-z <-> A-Z), and echoes live on RV32!
 */

#include "../rv_sup/rv_bridge.h"
#include "../unix_abi.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  URV3_MAGIC,
  16u,
  0u,
  4u
};

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  (void)arg;
  uint32_t asid = sys->getasid ();

  char b[40];
  b[0]  = '['; b[1]  = 'C'; b[2]  = 'A'; b[3]  = 'S'; b[4]  = 'E'; b[5]  = '-';
  b[6]  = 'R'; b[7]  = 'V'; b[8]  = ']'; b[9]  = ' '; b[10] = 'T'; b[11] = 'y';
  b[12] = 'p'; b[13] = 'e'; b[14] = ' '; b[15] = 'k'; b[16] = 'e'; b[17] = 'y';
  b[18] = 's'; b[19] = ' '; b[20] = '('; b[21] = 'a'; b[22] = '<'; b[23] = '-';
  b[24] = '>'; b[25] = 'A'; b[26] = ')'; b[27] = '\n'; b[28] = '>'; b[29] = ' ';
  b[30] = '\0';
  sys->puts (b);

  while (!sys->should_stop ())
    {
      int ch = sys->getc ();
      if (ch < 0)
        break;
      char out[4];
      if (ch == '\r' || ch == '\n')
        {
          out[0] = '\n'; out[1] = '>'; out[2] = ' '; out[3] = '\0';
          sys->puts (out);
        }
      else if (ch == 0x08 || ch == 0x7F)
        {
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
            }
        }
    }

  return (int)(0xC00u + (asid & 0xFFu));
}
