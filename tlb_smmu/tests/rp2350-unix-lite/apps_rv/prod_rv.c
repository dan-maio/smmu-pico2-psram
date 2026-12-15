/*
 * prod_rv.c - Native Hazard3 RISC-V POSIX SHM Producer (/PROD-RV.BIN).
 *
 * Publishes 1 KB checksummed frames into "ipc0" (@ 0x6FF00000) so ARM CONS.BIN
 * or RISC-V CONS-RV.BIN can consume them live across Core 0 <-> Core 1!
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
  3u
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

static unsigned
append_hex8 (char* dst, unsigned pos, uint32_t v)
{
  for (int sh = 28; sh >= 0; sh -= 4)
    {
      uint32_t d = (v >> sh) & 0xFu;
      dst[pos++] = (char)(d < 10u ? ('0' + d) : ('a' + (d - 10u)));
    }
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

  __atomic_store_n (&ring->magic, IPC_MAGIC, __ATOMIC_RELEASE);
  uint32_t seq = __atomic_load_n (&ring->seq_wr, __ATOMIC_ACQUIRE);

  while (!sys->should_stop ())
    {
      uint32_t rd = __atomic_load_n (&ring->seq_rd, __ATOMIC_ACQUIRE);
      if ((seq - rd) >= IPC_SLOTS)
        {
          sys->sleep_ms (15u);
          continue;
        }

      ipc_slot_t* sl   = &ring->slots[seq % IPC_SLOTS];
      uint32_t    seed = 0xA5000000u ^ (seq * 2654435761u);
      uint32_t    xsum = seq;
      for (uint32_t i = 0u; i < 254u; ++i)
        {
          uint32_t w     = seed ^ (i * 0x1010101u);
          sl->payload[i] = w;
          xsum ^= w;
        }
      sl->seq     = seq;
      sl->xor_sum = xsum;

      __atomic_store_n (&ring->seq_wr, seq + 1u, __ATOMIC_RELEASE);

      char     line[64];
      unsigned pos = 0u;
      line[pos++] = '['; line[pos++] = 'P'; line[pos++] = 'R'; line[pos++] = 'O';
      line[pos++] = 'D'; line[pos++] = '-'; line[pos++] = 'R'; line[pos++] = 'V';
      line[pos++] = ']'; line[pos++] = ' '; line[pos++] = 'i'; line[pos++] = 't';
      line[pos++] = 'e'; line[pos++] = 'r'; line[pos++] = '=';
      pos         = append_u32 (line, pos, seq);
      line[pos++] = ' '; line[pos++] = 'r'; line[pos++] = 'v'; line[pos++] = '3';
      line[pos++] = '2'; line[pos++] = ' '; line[pos++] = '0'; line[pos++] = 'x';
      pos         = append_hex8 (line, pos, (uint32_t)(uintptr_t)ring);
      line[pos++] = ' '; line[pos++] = 's'; line[pos++] = 'e'; line[pos++] = 'n';
      line[pos++] = 't'; line[pos++] = '\n';
      line[pos]   = '\0';
      sys->puts (line);

      seq++;
      for (uint32_t s = 0u; s < 3u && !sys->should_stop (); ++s)
        sys->sleep_ms (30u);
    }

  (void)sys->shm_close (name);
  return (int)(0xB00u + asid);
}
