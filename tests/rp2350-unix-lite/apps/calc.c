/*
 * calc.c - External standalone Cortex-M33 PIC userland app (NOT embedded in
 *          the kernel!) designed to be compiled on Linux and uploaded live
 *          over UART0 (`./shell.sh --push CALC.BIN`) onto FAT32 Partition 1,
 *          then executed via `exec CALC.BIN` or `spawn CALC.BIN VMEM.BIN`!
 *
 * Maps a private 8 MB float array at 0x60000000 in this process's ASID,
 * runs hardware-FPU float arithmetic (FPv5-SP-D16), writes /CALC.LOG to FAT32,
 * unmaps cleanly, and returns a checksum.
 */

#include "../unix_abi.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  UPIC_MAGIC,
  16u,
  0u,
  3u
};

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  uint32_t pid  = sys->getpid ();
  uint32_t cpu  = sys->getcpu ();
  uint32_t asid = sys->getasid ();

  float* a = (float*)sys->mmap ((void*)0x60000000u, 8u << 20, U_PROT_RW,
                                U_MAP_ANON | U_MAP_FIXED);
  if (a == U_MAP_FAILED)
    return -1;

  /* Hardware-FPU float dot-product across 16 pages (512 KB stride = 8 MB). */
  float sum = 0.0f;
  for (uint32_t i = 0u; i < 16u; ++i)
    {
      uint32_t idx = i * (512u * 256u); /* 512 KB stride in floats */
      float    x   = (float)(i + 1u);
      a[idx]       = x * 2.5f;
      sum += a[idx];
    }

  sys->yield ();

  /* Verify 2.5 * (1+2+...+16) = 2.5 * 136 = 340.0 exactly! */
  int isum = (int)(sum + 0.5f);
  int ok   = (isum == 340);

  /* Write result log /CALC.LOG to FAT32 so host can pull it back via --pull! */
  char msg[44];
  msg[0]  = 'C'; msg[1]  = 'A'; msg[2]  = 'L'; msg[3]  = 'C';
  msg[4]  = ' '; msg[5]  = 'P'; msg[6]  = 'I'; msg[7]  = 'D'; msg[8] = '=';
  msg[9]  = (char)('0' + (pid % 10u));
  msg[10] = ' '; msg[11] = 'C'; msg[12] = 'P'; msg[13] = 'U'; msg[14] = '=';
  msg[15] = (char)('0' + (cpu & 1u));
  msg[16] = ' '; msg[17] = 'A'; msg[18] = 'S'; msg[19] = 'I'; msg[20] = 'D';
  msg[21] = '='; msg[22] = (char)('0' + (asid % 10u));
  msg[23] = ' '; msg[24] = 'S'; msg[25] = 'U'; msg[26] = 'M'; msg[27] = '=';
  msg[28] = (char)('0' + ((isum / 100) % 10));
  msg[29] = (char)('0' + ((isum / 10) % 10));
  msg[30] = (char)('0' + (isum % 10));
  msg[31] = ' '; msg[32] = ok ? 'O' : 'F'; msg[33] = ok ? 'K' : 'A';
  msg[34] = '\n'; msg[35] = '\0';

  char fname[12];
  fname[0] = 'C'; fname[1] = 'A'; fname[2] = 'L'; fname[3] = 'C';
  fname[4] = ' '; fname[5] = ' '; fname[6] = ' '; fname[7] = ' ';
  fname[8] = 'L'; fname[9] = 'O'; fname[10] = 'G'; fname[11] = '\0';

  sys->puts (msg);
  (void)sys->write_file (fname, msg, 35u);
  sys->munmap (a, 8u << 20);
  (void)arg;
  return ok ? (int)(0x300u + asid) : -2;
}
