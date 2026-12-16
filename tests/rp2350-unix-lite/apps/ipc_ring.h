/*
 * ipc_ring.h - Shared lock-free 1 KB-slot ring buffer placed inside a POSIX
 *              named SHM segment (`"ipc0"`, 64 KB @ 0x6FF00000) for cross-ASID,
 *              cross-core IPC between prod-arm.elf and cons-arm.elf.
 */

#ifndef RP2350_IPC_RING_H_
#define RP2350_IPC_RING_H_

#include <stdint.h>

#define IPC_MAGIC     0x49504330u /* "IPC0" */
#define IPC_SLOTS     32u         /* 32 x 1 KB = 32 KB ring payload */
#define IPC_SHM_BYTES (64u << 10) /* 64 KB named POSIX SHM segment */

typedef struct ipc_slot
{
  uint32_t seq;
  uint32_t xor_sum;
  uint32_t payload[254]; /* 1024 bytes total per slot */
} ipc_slot_t;

typedef struct ipc_ring
{
  uint32_t   magic;
  uint32_t   seq_wr;   /* atomic producer sequence (LDREX/STREX coherent!) */
  uint32_t   seq_rd;   /* atomic consumer sequence */
  uint32_t   total_ok; /* atomic verified-message counter */
  uint32_t   pad[1020]; /* pad header to 4 KB page boundary */
  ipc_slot_t slots[IPC_SLOTS];
} ipc_ring_t;

#endif /* RP2350_IPC_RING_H_ */
