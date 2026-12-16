/*
 * vmem.c - Infinite-loop Cortex-M33 PIC userland app loaded from FAT32 (/VMEM.BIN).
 *
 * Maps a private 16 MB virtual array at 0x60000000 (identical VA to hello.bin
 * and smpapp.bin!), then loops infinitely until Ctrl-C (`sys->should_stop()`):
 *   - Writes & verifies 36 strided pages (144 KB > 128 KB SRAM pool -> live
 *     microSD swap-out + swap-in on every single iteration!)
 *   - Exercises private vmalloc(16 KB) + vfree()
 *   - Prints `VMEM iter=<loop> PID=<p> CPU=<c> ASID=<a> 16MB OK\n` to this
 *     process's dynamic virtual terminal channel!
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

/* Append unsigned decimal integer into stack buffer (pure PIC, zero libc). */
static unsigned
append_u32 (char* dst, unsigned pos, uint32_t v)
{
  char     tmp[12];
  unsigned n = 0u;
  do
    {
      tmp[n++] = (char)('0' + (v % 10u));
      v /= 10u;
    }
  while (v != 0u);
  while (n > 0u)
    dst[pos++] = tmp[--n];
  return pos;
}

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  uint32_t pid  = sys->getpid ();
  uint32_t asid = sys->getasid ();

  void* p = sys->mmap ((void*)0x60000000u, 16u << 20, U_PROT_RW,
                       U_MAP_ANON | U_MAP_FIXED);
  if (p == U_MAP_FAILED)
    return -1;

  volatile uint32_t* arr       = (volatile uint32_t*)p;
  uint32_t           total_bad = 0u;

  for (uint32_t iter = 0u; !sys->should_stop (); ++iter)
    {
      uint32_t cpu = sys->getcpu ();
      uint32_t sig = 0x55000000u ^ (asid << 16) ^ (iter << 8) ^ (arg & 0xFFu);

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
          vt[0]    = 0xDEADBEEFu ^ arg ^ iter;
          vt[4095] = 0xCAFEBABEu ^ asid ^ iter;
          if (vt[0] != (0xDEADBEEFu ^ arg ^ iter)
              || vt[4095] != (0xCAFEBABEu ^ asid ^ iter))
            bad++;
          sys->vfree (tmp);
        }

      total_bad += bad;

      /* Emit "VMEM iter=<iter> PID=<p> CPU=<c> ASID=<a> 16MB OK\n" */
      char     msg[60];
      unsigned pos = 0u;
      msg[pos++]   = 'V'; msg[pos++] = 'M'; msg[pos++] = 'E'; msg[pos++] = 'M';
      msg[pos++]   = ' '; msg[pos++] = 'i'; msg[pos++] = 't'; msg[pos++] = 'e';
      msg[pos++]   = 'r'; msg[pos++] = '=';
      pos          = append_u32 (msg, pos, iter);
      msg[pos++]   = ' '; msg[pos++] = 'P'; msg[pos++] = 'I'; msg[pos++] = 'D';
      msg[pos++]   = '=';
      pos          = append_u32 (msg, pos, pid);
      msg[pos++]   = ' '; msg[pos++] = 'C'; msg[pos++] = 'P'; msg[pos++] = 'U';
      msg[pos++]   = '='; msg[pos++] = (char)('0' + (cpu & 1u));
      msg[pos++]   = ' '; msg[pos++] = 'A'; msg[pos++] = 'S'; msg[pos++] = 'I';
      msg[pos++]   = 'D'; msg[pos++] = '=';
      pos          = append_u32 (msg, pos, asid);
      msg[pos++]   = ' '; msg[pos++] = '1'; msg[pos++] = '6'; msg[pos++] = 'M';
      msg[pos++]   = 'B'; msg[pos++] = ' ';
      msg[pos++]   = bad ? 'F' : 'O';
      msg[pos++]   = bad ? 'A' : 'K';
      msg[pos++]   = '\n';
      msg[pos]     = '\0';
      sys->puts (msg);

      /* Pause briefly between iterations while remaining responsive to Ctrl-C. */
      for (uint32_t s = 0u; s < 3u && !sys->should_stop (); ++s)
        sys->sleep_ms (40u);
    }

  sys->munmap (p, 16u << 20);
  return (total_bad == 0u) ? (int)(0x200u + asid) : -3;
}
