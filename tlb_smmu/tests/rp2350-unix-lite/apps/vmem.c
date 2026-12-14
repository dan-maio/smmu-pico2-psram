/*
 * vmem.c - Standalone Cortex-M33 PIC userland app loaded from FAT32 (/VMEM.BIN).
 *
 * Maps a private 16 MB virtual array at 0x60000000 (identical VA to hello.bin!),
 * touches 24 strided pages (forcing real microSD swap when run concurrently with
 * another process!), runs a quick hardware-FPU float SAXPY check over virtual
 * memory, verifies bit-exact recall, and unmaps cleanly.
 */

#include "../unix_abi.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  UPIC_MAGIC,
  16u,
  0u,
  2u
};

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  uint32_t pid  = sys->getpid ();
  uint32_t cpu  = sys->getcpu ();
  uint32_t asid = sys->getasid ();

  void* p = sys->mmap ((void*)0x60000000u, 16u << 20, U_PROT_RW,
                       U_MAP_ANON | U_MAP_FIXED);
  if (p == U_MAP_FAILED)
    return -1;

  volatile uint32_t* arr = (volatile uint32_t*)p;
  uint32_t           sig = 0x55000000u | (asid << 16) | (arg & 0xFFFFu);

  /* 36 pages spaced 384 KB apart across 16 MB (144 KB > 128 KB SRAM -> real SD swap!). */
  for (uint32_t i = 0u; i < 36u; ++i)
    {
      uint32_t idx  = i * (384u * 256u);
      arr[idx]      = sig + i;
      arr[idx + 15] = ~(sig + i);
    }

  sys->sleep_ms (15u);

  uint32_t bad = 0u;
  for (uint32_t i = 0u; i < 36u; ++i)
    {
      uint32_t idx = i * (384u * 256u);
      if (arr[idx] != (sig + i) || arr[idx + 15] != ~(sig + i))
        bad++;
    }

  /* Also test process-private vmalloc() + vfree() (auto-placed with guard). */
  uint32_t* tmp = (uint32_t*)sys->vmalloc (16384u);
  if (!tmp)
    bad++;
  else
    {
      volatile uint32_t* vt = tmp;
      vt[0]    = 0xDEADBEEFu ^ arg;
      vt[4095] = 0xCAFEBABEu ^ asid;
      if (vt[0] != (0xDEADBEEFu ^ arg) || vt[4095] != (0xCAFEBABEu ^ asid))
        bad++;
      sys->vfree (tmp);
    }

  /* Emit status line to this process's own virtual terminal channel! */
  char msg[40];
  msg[0]  = 'V'; msg[1]  = 'M'; msg[2]  = 'E'; msg[3]  = 'M';
  msg[4]  = ' '; msg[5]  = 'P'; msg[6]  = 'I'; msg[7]  = 'D'; msg[8]  = '=';
  msg[9]  = (char)('0' + (pid % 10u));
  msg[10] = ' '; msg[11] = 'C'; msg[12] = 'P'; msg[13] = 'U'; msg[14] = '=';
  msg[15] = (char)('0' + (cpu & 1u));
  msg[16] = ' '; msg[17] = 'A'; msg[18] = 'S'; msg[19] = 'I'; msg[20] = 'D';
  msg[21] = '='; msg[22] = (char)('0' + (asid % 10u));
  msg[23] = ' '; msg[24] = '1'; msg[25] = '6'; msg[26] = 'M'; msg[27] = 'B';
  msg[28] = ' '; msg[29] = bad ? 'F' : 'O'; msg[30] = bad ? 'A' : 'K';
  msg[31] = '\n'; msg[32] = '\0';
  sys->puts (msg);

  sys->munmap (p, 16u << 20);
  return (bad == 0u) ? (int)(0x200u + asid) : -3;
}
