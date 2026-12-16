/*
 * prod.c - Infinite-loop POSIX SHM Producer PIC app (/PROD.BIN).
 *
 * Opens the 64 KB POSIX named shared-memory segment "ipc0" (mapped into the
 * 1 MB global IPC window @ 0x6FF00000 by libtlb_smmu.a) and streams 1 KB
 * checksummed messages across a lock-free atomic ring buffer to CONS.BIN
 * (even across different ASIDs and different Cortex-M33 cores!) until Ctrl-C.
 */

#include "../unix_abi.h"
#include "ipc_ring.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  UPIC_MAGIC,
  16u,
  0u,
  5u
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
      /* Backpressure: wait if ring is full so consumer never loses a frame. */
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

      /* Publish with release semantics (emulated cross-core atomic!). */
      __atomic_store_n (&ring->seq_wr, seq + 1u, __ATOMIC_RELEASE);

      uint32_t cpu = sys->getcpu ();
      char     line[64];
      unsigned pos = 0u;
      line[pos++]  = '['; line[pos++] = 'P'; line[pos++] = 'R'; line[pos++] = 'O';
      line[pos++]  = 'D'; line[pos++] = ']'; line[pos++] = ' ';
      line[pos++]  = 'i'; line[pos++] = 't'; line[pos++] = 'e'; line[pos++] = 'r';
      line[pos++]  = '=';
      pos          = append_u32 (line, pos, seq);
      line[pos++]  = ' '; line[pos++] = 'c'; line[pos++] = 'p'; line[pos++] = 'u';
      line[pos++]  = '='; line[pos++] = (char)('0' + (cpu & 1u));
      line[pos++]  = ' '; line[pos++] = 'v'; line[pos++] = 'a'; line[pos++] = '=';
      line[pos++]  = '0'; line[pos++] = 'x';
      pos          = append_hex8 (line, pos, (uint32_t)(uintptr_t)ring);
      line[pos++]  = ' '; line[pos++] = 's'; line[pos++] = 'e'; line[pos++] = 'n';
      line[pos++]  = 't'; line[pos++] = '\n';
      line[pos]    = '\0';
      sys->puts (line);

      seq++;
      for (uint32_t s = 0u; s < 3u && !sys->should_stop (); ++s)
        sys->sleep_ms (30u);
    }

  (void)sys->shm_close (name);
  return (int)(0x500u + asid);
}
