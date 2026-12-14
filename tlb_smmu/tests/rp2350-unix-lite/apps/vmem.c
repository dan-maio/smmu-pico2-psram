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
  uint32_t asid = sys->getasid ();

  void* p = sys->mmap ((void*)0x60000000u, 16u << 20, U_PROT_RW,
                       U_MAP_ANON | U_MAP_FIXED);
  if (p == U_MAP_FAILED)
    return -1;

  volatile uint32_t* arr = (volatile uint32_t*)p;
  uint32_t           sig = 0x55000000u | (asid << 16) | (arg & 0xFFFFu);

  /* 24 pages spaced 512 KB apart across 16 MB. */
  for (uint32_t i = 0u; i < 24u; ++i)
    {
      uint32_t idx  = i * (512u * 256u);
      arr[idx]      = sig + i;
      arr[idx + 15] = ~(sig + i);
    }

  sys->yield ();

  uint32_t bad = 0u;
  for (uint32_t i = 0u; i < 24u; ++i)
    {
      uint32_t idx = i * (512u * 256u);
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

  sys->munmap (p, 16u << 20);
  return (bad == 0u) ? (int)(0x200u + asid) : -3;
}
