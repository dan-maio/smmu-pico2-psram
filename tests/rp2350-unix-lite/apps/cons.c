/*
 * cons.c - shared-memory consumer (/cons-arm.elf), runs until killed.
 *
 * Attaches to the 64 KB named shared-memory segment "ipc0" (at 0x6FF00000),
 * receives every 1 KB frame PROD publishes (lock-free, across cores and
 * address spaces), checks its 254 words and XOR checksum, counts it in the
 * shared atomic total_ok, and prints a status line per frame.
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

  uint32_t bad = 0u;
  uint32_t rd  = __atomic_load_n (&ring->seq_rd, __ATOMIC_ACQUIRE);

  while (!sys_should_stop ())
    {
      uint32_t wr = __atomic_load_n (&ring->seq_wr, __ATOMIC_ACQUIRE);
      if (rd >= wr)
        {
          usleep (10000u);
          continue;
        }

      const ipc_slot_t* sl   = &ring->slots[rd % IPC_SLOTS];
      uint32_t          xsum = sl->seq;
      for (uint32_t i = 0u; i < 254u; ++i)
        xsum ^= sl->payload[i];

      int ok = (sl->seq == rd && xsum == sl->xor_sum);
      if (!ok)
        bad++;

      /* Cross-core atomic increment (emulated LDREX/STREX in 0x6FF00000). */
      uint32_t tot = __atomic_fetch_add (&ring->total_ok, ok ? 1u : 0u,
                                         __ATOMIC_RELAXED)
                     + (ok ? 1u : 0u);
      __atomic_store_n (&ring->seq_rd, rd + 1u, __ATOMIC_RELEASE);

      printf ("[CONS] iter=%lu cpu=%d tot=%lu %s\n", (unsigned long)rd,
              sched_getcpu () & 1, (unsigned long)tot, ok ? "OK" : "FA");
      rd++;
    }

  (void)sys_shm_close ("ipc0");
  return (bad == 0u) ? (int)(0x600u + asid) : -2;
}
