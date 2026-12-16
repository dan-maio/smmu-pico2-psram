/*
 * cons_rv.c - Native Hazard3 RISC-V POSIX SHM Consumer (/CONS-RV.BIN).
 *
 * Attaches to the exact same 64 KB POSIX SHM segment "ipc0" (@ 0x6FF00000)
 * as ARM PROD.BIN! Reads & verifies every 1 KB frame published by ARM (or
 * RISC-V) using real RV32A AMOADD.W cross-architecture atomics until killed.
 */

#include "../apps/ipc_ring.h"
#include "../rv_sup/rv_bridge.h"
#include "../unix_abi.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  URV3_MAGIC,
  16u,
  0u,
  2u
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
  (void)arg;
  uint32_t asid = sys->getasid ();

  char name[8];
  name[0] = 'i'; name[1] = 'p'; name[2] = 'c'; name[3] = '0'; name[4] = '\0';

  ipc_ring_t* ring = (ipc_ring_t*)sys->shm_open (name, IPC_SHM_BYTES, U_SHM_CREAT);
  if (!ring)
    return -1;

  uint32_t bad = 0u;
  uint32_t rd  = __atomic_load_n (&ring->seq_rd, __ATOMIC_ACQUIRE);

  while (!sys->should_stop ())
    {
      uint32_t wr = __atomic_load_n (&ring->seq_wr, __ATOMIC_ACQUIRE);
      if (rd >= wr)
        {
          sys->sleep_ms (10u);
          continue;
        }

      const ipc_slot_t* sl   = &ring->slots[rd % IPC_SLOTS];
      uint32_t          xsum = sl->seq;
      for (uint32_t i = 0u; i < 254u; ++i)
        xsum ^= sl->payload[i];

      int ok = (sl->seq == rd && xsum == sl->xor_sum);
      if (!ok)
        bad++;

      /* Cross-architecture atomic fetch-add inside 0x6FF00000 SHM (SIO lock 31)! */
      uint32_t tot = sys->atomic_add (&ring->total_ok, ok ? 1u : 0u)
                     + (ok ? 1u : 0u);
      __atomic_store_n (&ring->seq_rd, rd + 1u, __ATOMIC_RELEASE);

      char     line[64];
      unsigned pos = 0u;
      line[pos++] = '['; line[pos++] = 'C'; line[pos++] = 'O'; line[pos++] = 'N';
      line[pos++] = 'S'; line[pos++] = '-'; line[pos++] = 'R'; line[pos++] = 'V';
      line[pos++] = ']'; line[pos++] = ' '; line[pos++] = 'i'; line[pos++] = 't';
      line[pos++] = 'e'; line[pos++] = 'r'; line[pos++] = '=';
      pos         = append_u32 (line, pos, rd);
      line[pos++] = ' '; line[pos++] = 'r'; line[pos++] = 'v'; line[pos++] = '3';
      line[pos++] = '2'; line[pos++] = ' '; line[pos++] = 't'; line[pos++] = 'o';
      line[pos++] = 't'; line[pos++] = '=';
      pos         = append_u32 (line, pos, tot);
      line[pos++] = ' ';
      line[pos++] = ok ? 'O' : 'F';
      line[pos++] = ok ? 'K' : 'A';
      line[pos++] = '\n';
      line[pos]   = '\0';
      sys->puts (line);

      rd++;
    }

  (void)sys->shm_close (name);
  return (bad == 0u) ? (int)(0xA00u + asid) : -2;
}
