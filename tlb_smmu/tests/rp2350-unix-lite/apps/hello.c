/*
 * hello.c - Standalone Cortex-M33 PIC userland app loaded from FAT32 (/HELLO.BIN).
 *
 * Runs natively at 250 MHz in its own µOS++ IIIe SMP thread + private ASID
 * address space! Maps 4 MB at 0x60000000, writes a log file to FAT32, and
 * verifies private virtual memory isolation.
 */

#include "../unix_abi.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  UPIC_MAGIC,
  16u, /* entry_offset: .text.app_entry starts right after 16-byte header */
  0u,  /* patched or ignored (loader uses FAT32 file size) */
  1u
};

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  uint32_t pid  = sys->getpid ();
  uint32_t cpu  = sys->getcpu ();
  uint32_t asid = sys->getasid ();

  /* Map a 4 MB private array at 0x60000000 in this process's private ASID! */
  void* p = sys->mmap ((void*)0x60000000u, 4u << 20, U_PROT_RW,
                       U_MAP_ANON | U_MAP_FIXED);
  if (p == U_MAP_FAILED)
    return -1;

  volatile uint32_t* arr = (volatile uint32_t*)p;
  uint32_t           sig = 0x11000000u | (pid << 16) | (arg & 0xFFFFu);

  /* Touch 12 pages across 4 MB (320 KB stride). */
  for (uint32_t i = 0u; i < 12u; ++i)
    {
      uint32_t idx = i * (320u * 256u); /* 320 KB in uint32_t */
      arr[idx]     = sig ^ i;
      arr[idx + 7] = ~(sig ^ i);
    }

  sys->sleep_ms (15u);

  uint32_t bad = 0u;
  for (uint32_t i = 0u; i < 12u; ++i)
    {
      uint32_t idx = i * (320u * 256u);
      if (arr[idx] != (sig ^ i) || arr[idx + 7] != ~(sig ^ i))
        bad++;
    }

  /* Write a small ASCII status file back to FAT32 Partition 1! */
  char msg[40];
  /* Build "HELLO PID=x CPU=x ASID=x OK\n" with zero libc dependency (PIC!). */
  msg[0]  = 'H'; msg[1]  = 'E'; msg[2]  = 'L'; msg[3]  = 'L'; msg[4]  = 'O';
  msg[5]  = ' '; msg[6]  = 'P'; msg[7]  = 'I'; msg[8]  = 'D'; msg[9]  = '=';
  msg[10] = (char)('0' + (pid % 10u));
  msg[11] = ' '; msg[12] = 'C'; msg[13] = 'P'; msg[14] = 'U'; msg[15] = '=';
  msg[16] = (char)('0' + (cpu & 1u));
  msg[17] = ' '; msg[18] = 'A'; msg[19] = 'S'; msg[20] = 'I'; msg[21] = 'D';
  msg[22] = '='; msg[23] = (char)('0' + (asid % 10u));
  msg[24] = ' '; msg[25] = bad ? 'F' : 'O'; msg[26] = bad ? 'A' : 'K';
  msg[27] = '\n'; msg[28] = '\0';

  char fname[12];
  fname[0] = 'H'; fname[1] = 'E'; fname[2] = 'L'; fname[3] = 'L';
  fname[4] = 'O'; fname[5] = ' '; fname[6] = ' '; fname[7] = ' ';
  fname[8] = 'L'; fname[9] = 'O'; fname[10] = 'G'; fname[11] = '\0';

  sys->puts (msg);
  (void)sys->write_file (fname, msg, 28u);
  sys->munmap (p, 4u << 20);
  return (bad == 0u) ? (int)(0x100u + asid) : -2;
}
