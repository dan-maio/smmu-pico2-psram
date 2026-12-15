/*
 * quiet_rv.c - Headless (no-terminal) Hazard3 RISC-V PIC userland app
 *              (/QUIET-RV.BIN): quiet.c built for RV32 (URV3 header).
 *
 * Demonstrates an app that does NOT need a terminal window:
 *   - Never calls sys->puts(), sys->put_hex(), or sys->put_dec(), so the
 *     kernel leaves TTY=none and mux.py opens ZERO terminal panes/PTYs!
 *   - Maps a private 1 MB virtual buffer @ 0x60000000 in its own ASID,
 *     verifies it, writes "done!\n" to /XXX.TXT on FAT32 Partition 1,
 *     unmaps cleanly, and exits with 0x700 + asid.
 */

#include "../unix_abi.h"
#include "../rv_sup/rv_bridge.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  URV3_MAGIC,
  16u,
  0u,
  7u
};

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  uint32_t asid = sys->getasid ();

  void* p = sys->mmap ((void*)0x60000000u, 1u << 20, U_PROT_RW,
                       U_MAP_ANON | U_MAP_FIXED);
  if (p == U_MAP_FAILED)
    return -1;

  volatile uint32_t* buf = (volatile uint32_t*)p;
  buf[0]                 = 0x77000000u ^ arg ^ asid;
  buf[262143]            = ~buf[0];
  sys->sleep_ms (20u);
  int ok = (buf[0] == (0x77000000u ^ arg ^ asid)) && (buf[262143] == ~buf[0]);

  /* Write "done!\n" to /XXX.TXT on FAT32 Partition 1 (stack-only PIC). */
  char msg[8];
  msg[0] = 'd'; msg[1] = 'o'; msg[2] = 'n'; msg[3] = 'e';
  msg[4] = '!'; msg[5] = '\n'; msg[6] = '\0';

  char fname[12];
  fname[0] = 'X'; fname[1] = 'X'; fname[2] = 'X'; fname[3] = ' ';
  fname[4] = ' '; fname[5] = ' '; fname[6] = ' '; fname[7] = ' ';
  fname[8] = 'T'; fname[9] = 'X'; fname[10] = 'T'; fname[11] = '\0';

  int wr = sys->write_file (fname, msg, 6u);
  sys->munmap (p, 1u << 20);
  return (ok && wr == 0) ? (int)(0x700u + asid) : -2;
}
