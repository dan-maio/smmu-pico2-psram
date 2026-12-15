/*
 * hello_rv.c - Native Hazard3 RISC-V PIC userland app (/H-RV.BIN).
 *
 * Maps 4 MB private virtual memory @ 0x60000000 (trapped via Hazard3 PMP ->
 * Core 0 libtlb_smmu.a!), verifies 12 strided pages, prints status to its own
 * dynamic mux.py window, writes /HELLORV.LOG to FAT32, and exits cleanly.
 */

#include "../rv_sup/rv_bridge.h"
#include "../unix_abi.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  URV3_MAGIC,
  16u,
  0u,
  1u
};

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

  void* p = sys->mmap ((void*)0x60000000u, 4u << 20, U_PROT_RW,
                       U_MAP_ANON | U_MAP_FIXED);
  if (p == U_MAP_FAILED)
    return -1;

  volatile uint32_t* arr = (volatile uint32_t*)p;
  uint32_t           sig = 0x33000000u | (pid << 16) | (arg & 0xFFFFu);

  for (uint32_t i = 0u; i < 12u; ++i)
    {
      uint32_t idx = i * (320u * 256u);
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

  /* Build "HELLO-RV PID=X RV32 ASID=A OK\n" (stack-only PIC). */
  char     msg[48];
  unsigned pos = 0u;
  msg[pos++] = 'H'; msg[pos++] = 'E'; msg[pos++] = 'L'; msg[pos++] = 'L';
  msg[pos++] = 'O'; msg[pos++] = '-'; msg[pos++] = 'R'; msg[pos++] = 'V';
  msg[pos++] = ' '; msg[pos++] = 'P'; msg[pos++] = 'I'; msg[pos++] = 'D';
  msg[pos++] = '=';
  pos        = append_u32 (msg, pos, pid);
  msg[pos++] = ' '; msg[pos++] = 'R'; msg[pos++] = 'V'; msg[pos++] = '3';
  msg[pos++] = '2'; msg[pos++] = ' '; msg[pos++] = 'A'; msg[pos++] = 'S';
  msg[pos++] = 'I'; msg[pos++] = 'D'; msg[pos++] = '=';
  pos        = append_u32 (msg, pos, asid);
  msg[pos++] = ' ';
  msg[pos++] = bad ? 'F' : 'O';
  msg[pos++] = bad ? 'A' : 'K';
  msg[pos++] = '\n';
  msg[pos]   = '\0';

  char fname[12];
  fname[0] = 'H'; fname[1] = 'E'; fname[2] = 'L'; fname[3] = 'L';
  fname[4] = 'O'; fname[5] = 'R'; fname[6] = 'V'; fname[7] = ' ';
  fname[8] = 'L'; fname[9] = 'O'; fname[10] = 'G'; fname[11] = '\0';

  sys->puts (msg);
  (void)sys->write_file (fname, msg, pos);
  sys->munmap (p, 4u << 20);
  return (bad == 0u) ? (int)(0x900u + asid) : -2;
}
