/*
 * tpc_split.c - TPC-SPLIT: a sender app and a receiver app (two separate
 *               processes) talking through two mailboxes in a named shared
 *               memory region. One source, four .ELF apps:
 *
 *     tsnd-arm.elf     sender,   ARM        (-DTPCS_SENDER)
 *     trcv-arm.elf     receiver, ARM
 *     tsnd-riscv.elf  sender,   RISC-V     (-DTPCS_SENDER)
 *     trcv-riscv.elf  receiver, RISC-V
 *
 * Any pair works: 2 ARM, 2 RISC-V, or 1 ARM + 1 RISC-V, on either root,
 * e.g. `spawn tsnd-arm.elf trcv-riscv.elf`. A guest app (the other ISA than the
 * root's) runs on Core 1; shared memory works across ISAs.
 *
 * The region "tpcs" (4 KB, sys_shm_open) holds two mailboxes:
 *   mbox[0]  sender -> receiver: "PING-0001-FROM-ARM-0"
 *   mbox[1]  receiver -> sender: "PONG-0001-FROM-HZ3-1"
 * (20 characters: kind, round, ISA = ARM or HZ3 (Hazard3), CPU.)
 * Ping-pong, TPCS_ROUNDS rounds: the sender puts a PING in mbox[0] and
 * waits for the PONG in mbox[1]; the receiver waits for the PING, checks
 * it, and answers with the PONG of the same round. Each side checks the
 * length, the kind and the round of what it gets.
 *
 * Each mailbox flag `full` is changed only with sys_atomic_add(), atomic
 * across cores and ISAs. The last app to leave unlinks the region, so the
 * next run starts from a zeroed one; after a `kill`, remove it by hand with
 * `shm rm tpcs`.
 *
 * Exit code: TSND 0x30 + good rounds, TRCV 0x40 + good rounds (0x3a / 0x4a
 * when all 10 are right), negative on error.
 */
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

#ifdef __riscv
#define TPCS_ISA  "HZ3"
#define TPCS_SUFX "-RV] "
#else
#define TPCS_ISA  "ARM"
#define TPCS_SUFX "] "
#endif

#ifdef TPCS_SENDER
#define TPCS_TAG  "[TSND" TPCS_SUFX
#define TPCS_EXIT 0x30u
#else
#define TPCS_TAG  "[TRCV" TPCS_SUFX
#define TPCS_EXIT 0x40u
#endif

#define TPCS_ROUNDS   10u
#define TPCS_MSG_LEN  20u
#define TPCS_SHM      "tpcs"
#define TPCS_SHM_SIZE 4096u
#define TPCS_FIRST_MS 15000u /* the other app may be started later */
#define TPCS_WAIT_MS  2000u  /* then, at most this between messages */

typedef struct
{
  volatile uint32_t full; /* 0 = empty, 1 = a message waits */
  volatile uint32_t seq;  /* round of the message */
  volatile char     msg[TPCS_MSG_LEN + 1u];
} mbox_t;

typedef struct
{
  volatile uint32_t joined; /* apps that opened the region */
  volatile uint32_t left;   /* apps that finished */
  mbox_t            mbox[2];
} shared_t;

/* Wait until mailbox `m` has `full == want`. 0 = yes, -1 = timeout/stop. */
static int
wait_full (mbox_t* m, uint32_t want, uint32_t max_ms)
{
  for (uint32_t ms = 0u; sys_atomic_add (&m->full, 0u) != want; ++ms)
    {
      if (sys_should_stop () || ms >= max_ms)
        return -1;
      usleep (1000u);
    }
  return 0;
}

/* Put "<kind>-<round>-FROM-<ISA>-<cpu>" (20 chars) into an empty mailbox. */
static int
send (mbox_t* m, const char* kind, uint32_t round, uint32_t max_ms)
{
  if (wait_full (m, 0u, max_ms) != 0)
    return -1;
  char t[TPCS_MSG_LEN + 1u];
  snprintf (t, sizeof t, "%s-%04lu-FROM-" TPCS_ISA "-%d", kind, (unsigned long)round,
            sched_getcpu () & 1);
  for (unsigned i = 0u; i <= TPCS_MSG_LEN; ++i)
    m->msg[i] = t[i];
  m->seq = round;
  (void)sys_atomic_add (&m->full, 1u); /* publish */
  return 0;
}

/* Take the message out of a full mailbox and check it.
 * 1 = right, 0 = wrong, -1 = none in time. */
static int
receive (mbox_t* m, const char* kind, uint32_t round, uint32_t max_ms)
{
  if (wait_full (m, 1u, max_ms) != 0)
    return -1;
  char     got[TPCS_MSG_LEN + 1u];
  unsigned len = 0u;
  while (len <= TPCS_MSG_LEN && (got[len] = m->msg[len]) != '\0')
    len++;
  got[TPCS_MSG_LEN] = '\0';
  uint32_t seq      = m->seq;
  (void)sys_atomic_add (&m->full, (uint32_t)-1); /* empty again */

  int ok = (len == TPCS_MSG_LEN && seq == round && strncmp (got, kind, 4) == 0);
  printf (TPCS_TAG "cpu=%d got #%lu '%s' %s\n", sched_getcpu () & 1, (unsigned long)seq,
          got, ok ? "OK" : "BAD");
  return ok;
}

int
main (void)
{
  shared_t* sh = (shared_t*)sys_shm_open (TPCS_SHM, TPCS_SHM_SIZE, SHM_CREAT);
  if (!sh)
    {
      printf (TPCS_TAG "shm_open failed\n");
      return -1;
    }
  uint32_t first = sys_atomic_add (&sh->joined, 1u) == 0u;
  printf (TPCS_TAG "pid=%d cpu=%d %s\n", getpid (), sched_getcpu () & 1,
          first ? "shm 'tpcs' created, waiting for the other app" : "shm 'tpcs' opened");

  uint32_t good = 0u;
  for (uint32_t r = 1u; r <= TPCS_ROUNDS; ++r)
    {
      uint32_t max_ms = (r == 1u) ? TPCS_FIRST_MS : TPCS_WAIT_MS;
      int      rc;
#ifdef TPCS_SENDER
      if (send (&sh->mbox[0], "PING", r, max_ms) != 0)
        break;
      rc = receive (&sh->mbox[1], "PONG", r, max_ms);
#else
      rc = receive (&sh->mbox[0], "PING", r, max_ms);
      if (rc >= 0 && send (&sh->mbox[1], "PONG", r, max_ms) != 0)
        rc = -1;
#endif
      if (rc < 0)
        break;
      good += (uint32_t)rc;
    }

  printf (TPCS_TAG "%lu/%u rounds %s\n", (unsigned long)good, TPCS_ROUNDS,
          good == TPCS_ROUNDS ? "OK" : "FAIL");

  /* The last one out removes the region (next run starts zeroed). */
  uint32_t last = sys_atomic_add (&sh->left, 1u) + 1u >= sys_atomic_add (&sh->joined, 0u);
  (void)sys_shm_close (TPCS_SHM);
  if (last)
    (void)sys_shm_unlink (TPCS_SHM);

  return (good == TPCS_ROUNDS) ? (int)(TPCS_EXIT + good) : -2;
}
