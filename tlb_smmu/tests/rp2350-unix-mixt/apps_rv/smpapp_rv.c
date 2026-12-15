/*
 * smpapp_rv.c - Multi-threaded Hazard3 RISC-V PIC app (/SMPAPP-RV.BIN).
 *
 * When booted under --root riscv (Option 1C), spawns a second unpinned
 * Hazard3 SMP thread via sys->thread_create() sharing the same private 8 MB
 * ASID space across Core 0 + Core 1, continuously checking both halves until
 * killed! (Under --root arm, runs single-threaded gracefully on Core 1 RV32.)
 */

#include "../../rp2350-unix-lite/unix_abi.h"
#include "../shared/guest_bridge.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  URV3_MAGIC,
  16u,
  0u,
  6u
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

static void
log_step (const unix_api_t* sys, char who, uint32_t iter, uint32_t step)
{
  uint32_t cpu = sys->getcpu ();
  char     buf[48];
  unsigned p = 0u;
  buf[p++] = '['; buf[p++] = 'S'; buf[p++] = 'M'; buf[p++] = 'P';
  buf[p++] = '-'; buf[p++] = 'R'; buf[p++] = 'V'; buf[p++] = ' ';
  buf[p++] = 't'; buf[p++] = who; buf[p++] = ']'; buf[p++] = ' ';
  buf[p++] = 'i'; buf[p++] = 't'; buf[p++] = 'e'; buf[p++] = 'r';
  buf[p++] = '=';
  p        = append_u32 (buf, p, iter);
  buf[p++] = ' '; buf[p++] = 'c'; buf[p++] = 'p'; buf[p++] = 'u';
  buf[p++] = '='; buf[p++] = (char)('0' + (cpu & 1u));
  buf[p++] = ' '; buf[p++] = 's'; buf[p++] = 't'; buf[p++] = 'e';
  buf[p++] = 'p'; buf[p++] = '=';
  p        = append_u32 (buf, p, step);
  buf[p++] = '\n';
  buf[p]   = '\0';
  sys->puts (buf);
}

static __attribute__ ((noinline)) int
worker_fn (const unix_api_t* sys, uint32_t arg)
{
  volatile uint32_t* hi = (volatile uint32_t*)0x60400000u; /* upper 4 MB */
  uint32_t           iter = 0u;

  while (!sys->should_stop ())
    {
      uint32_t bad = 0u;
      for (uint32_t s = 0u; s < 4u && !sys->should_stop (); ++s)
        {
          uint32_t idx = s * 16384u;
          uint32_t pat = 0xB1000000u ^ (iter << 12) ^ (arg + s);
          hi[idx]      = pat;
          if (hi[idx] != pat)
            bad++;
          log_step (sys, '1', iter, s);
          sys->sleep_ms (25u);
        }
      if (bad != 0u)
        return -10;
      iter++;
    }
  return 0;
}

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  uint32_t asid = sys->getasid ();
  void*    base = sys->mmap ((void*)0x60000000u, 8u << 20, U_PROT_RW,
                             U_MAP_ANON | U_MAP_FIXED);
  if (base == U_MAP_FAILED)
    return -1;

  int                tid  = sys->thread_create (worker_fn, arg ^ 0x55u);
  volatile uint32_t* lo   = (volatile uint32_t*)0x60000000u; /* lower 4 MB */
  uint32_t           iter = 0u;
  uint32_t           bad  = 0u;

  while (!sys->should_stop ())
    {
      for (uint32_t s = 0u; s < 4u && !sys->should_stop (); ++s)
        {
          uint32_t idx = s * 16384u;
          uint32_t pat = 0xA1000000u ^ (iter << 12) ^ (arg + s);
          lo[idx]      = pat;
          if (lo[idx] != pat)
            bad++;
          log_step (sys, '0', iter, s);
          sys->sleep_ms (25u);
        }
      iter++;
    }

  int wrc = (tid > 0) ? sys->thread_join (tid) : 0;

  char okm[32];
  unsigned p = 0u;
  okm[p++] = '['; okm[p++] = 'S'; okm[p++] = 'M'; okm[p++] = 'P';
  okm[p++] = '-'; okm[p++] = 'R'; okm[p++] = 'V'; okm[p++] = ']';
  okm[p++] = ' '; okm[p++] = 't'; okm[p++] = '0'; okm[p++] = '+';
  okm[p++] = 't'; okm[p++] = '1'; okm[p++] = ' '; okm[p++] = '8';
  okm[p++] = 'M'; okm[p++] = 'B'; okm[p++] = ' ';
  okm[p++] = (bad == 0u && wrc == 0) ? 'O' : 'F';
  okm[p++] = (bad == 0u && wrc == 0) ? 'K' : 'A';
  okm[p++] = '\n'; okm[p] = '\0';
  sys->puts (okm);

  sys->munmap (base, 8u << 20);
  return (bad == 0u && wrc == 0) ? (int)(0xE00u + asid) : -2;
}
