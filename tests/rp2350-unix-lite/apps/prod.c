/*
 * prod.c - shared-memory producer (/prod-arm.elf), runs until killed.
 *
 * Opens the 64 KB named shared-memory segment "ipc0" (in the 1 MB global
 * IPC window at 0x6FF00000) and streams 1 KB checksummed frames through a
 * lock-free ring to CONS (across address spaces and cores).
 */
#ifdef __linux__
#include "../../rp2350-unix-mixt/host/unix_host.h"
#else
#include "unix.h"
#endif
#include "ipc_ring.h"

int
main (void)
{
  uint32_t asid = sys_getasid ();

  ipc_ring_t* ring = (ipc_ring_t*)sys_shm_open ("ipc0", IPC_SHM_BYTES, SHM_CREAT);
  if (!ring)
    return -1;

  __atomic_store_n (&ring->magic, IPC_MAGIC, __ATOMIC_RELEASE);
  uint32_t seq = __atomic_load_n (&ring->seq_wr, __ATOMIC_ACQUIRE);

  while (!sys_should_stop ())
    {
      /* Backpressure: wait while the ring is full, so no frame is lost. */
      uint32_t rd = __atomic_load_n (&ring->seq_rd, __ATOMIC_ACQUIRE);
      if ((seq - rd) >= IPC_SLOTS)
        {
          usleep (15000u);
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

      /* Publish with release semantics (an emulated cross-core atomic). */
      __atomic_store_n (&ring->seq_wr, seq + 1u, __ATOMIC_RELEASE);

      printf ("[PROD] iter=%lu cpu=%d va=%p sent\n", (unsigned long)seq,
              sched_getcpu () & 1, (void*)ring);

      seq++;
      for (uint32_t s = 0u; s < 3u && !sys_should_stop (); ++s)
        usleep (30000u);
    }

  (void)sys_shm_close ("ipc0");
  return (int)(0x500u + asid);
}
