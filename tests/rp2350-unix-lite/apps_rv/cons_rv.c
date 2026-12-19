/*
 * cons_rv.c - SHM consumer (/cons-riscv.elf), RISC-V.
 *
 * Opens the shared region "ipc0" (ipc_ring.h) and, until killed, reads and
 * checks each frame the producer writes, counting the good ones with a
 * cross-ISA atomic add.
 */
#ifdef __linux__
#include "../../rp2350-unix-mixt/host/unix_host.h"
#else
#include "unix.h"
#endif
#include "../apps/ipc_ring.h"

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

      /* Cross-architecture atomic fetch-add in the SHM window. */
      uint32_t tot = sys_atomic_add (&ring->total_ok, ok ? 1u : 0u)
                     + (ok ? 1u : 0u);
      __atomic_store_n (&ring->seq_rd, rd + 1u, __ATOMIC_RELEASE);

      printf ("[CONS-RV] iter=%lu rv32 tot=%lu %s\n", (unsigned long)rd,
              (unsigned long)tot, ok ? "OK" : "FA");

      rd++;
    }

  (void)sys_shm_close ("ipc0");
  return (bad == 0u) ? (int)(0xA00u + asid) : -2;
}
