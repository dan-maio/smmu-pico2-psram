/*
 * tpc.c - Thread producer/consumer test app: tpc-arm.elf (ARM) and tpc-riscv.elf
 *         (Hazard3 RISC-V), from this one source.
 *
 * Two threads of one process talk through a mailbox in the process's own
 * virtual memory (0x60000000):
 *   - the worker thread (producer) writes TPC_COUNT strings of exactly
 *     20 characters, "PING-0001-FROM-CPU0!" ... ("0001" = sequence number,
 *     "0" = the CPU it ran on);
 *   - the main thread (consumer) waits for each one, checks its length and
 *     sequence number, prints it and empties the mailbox.
 * The mailbox flag `full` is changed only with sys_atomic_add(), which is
 * coherent across both cores (and both ISAs).
 *
 * Threads exist only for apps of the root's ISA (tpc-arm.elf on the ARM root,
 * tpc-riscv.elf on the RISC-V root). Run as a guest on Core 1,
 * sys_thread_create() returns -1: the app then alternates producer and
 * consumer in one thread, so the same file still runs and checks the
 * mailbox.
 *
 * Exit code: 0x20 + messages received when all are right, negative on error.
 */
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

#ifdef __riscv
#define TPC_TAG "[TPC-RV] "
#else
#define TPC_TAG "[TPC] "
#endif

#define TPC_COUNT   10u          /* messages to send */
#define TPC_MSG_LEN 20u          /* characters per message */
#define TPC_VA      0x60000000u  /* where the mailbox is mapped */
#define TPC_MAP     4096u        /* one page */
#define TPC_WAIT_MS 2000u        /* give up after this long without progress */

/* The mailbox, in the mapped page (shared by all threads of the process). */
typedef struct
{
  volatile uint32_t full;   /* 0 = empty, 1 = a message waits */
  volatile uint32_t seq;    /* sequence number of the message */
  volatile uint32_t stop;   /* consumer -> producer: give up */
  volatile char     msg[TPC_MSG_LEN + 1u];
} mbox_t;

static uint32_t
flag_get (volatile uint32_t* f)
{
  return sys_atomic_add (f, 0u); /* atomic read */
}

/* ---- producer: one message ---- */

/* Returns 0 when sent, -1 when the mailbox stayed full too long. */
static int
produce (mbox_t* mb, uint32_t seq, int may_wait)
{
  uint32_t waited = 0u;
  while (flag_get (&mb->full) != 0u)
    {
      if (!may_wait || mb->stop || sys_should_stop () || waited >= TPC_WAIT_MS)
        return -1;
      usleep (1000u);
      waited++;
    }

  /* "PING-0001-FROM-CPU0!" = 4+1+4+1+4+1+4+1 = 20 characters */
  char m[TPC_MSG_LEN + 1u];
  snprintf (m, sizeof m, "PING-%04lu-FROM-CPU%d!", (unsigned long)seq, sched_getcpu () & 1);
  for (unsigned i = 0u; i <= TPC_MSG_LEN; ++i)
    mb->msg[i] = m[i];
  mb->seq = seq;
  (void)sys_atomic_add (&mb->full, 1u); /* publish: the consumer may read */
  return 0;
}

/* The worker thread: produces TPC_COUNT messages into the mailbox. */
static int
producer_thread (void* arg)
{
  mbox_t* mb = (mbox_t*)arg;
  for (uint32_t s = 1u; s <= TPC_COUNT; ++s)
    if (produce (mb, s, 1) != 0)
      return -1;
  return 0;
}

/* ---- consumer: one message ---- */

/* Returns 1 when a right message was received, 0 when it was wrong,
 * -1 when none came in time. */
static int
consume (mbox_t* mb, uint32_t want, int may_wait)
{
  uint32_t waited = 0u;
  while (flag_get (&mb->full) == 0u)
    {
      if (!may_wait || sys_should_stop () || waited >= TPC_WAIT_MS)
        return -1;
      usleep (1000u);
      waited++;
    }

  char     got[TPC_MSG_LEN + 1u];
  unsigned len = 0u;
  while (len <= TPC_MSG_LEN && (got[len] = mb->msg[len]) != '\0')
    len++;
  got[TPC_MSG_LEN] = '\0';
  uint32_t seq     = mb->seq;
  (void)sys_atomic_add (&mb->full, (uint32_t)-1); /* mailbox empty again */

  int ok = (len == TPC_MSG_LEN && seq == want);
  printf (TPC_TAG "cons cpu=%d got #%lu '%s' len=%u %s\n", sched_getcpu () & 1,
          (unsigned long)seq, got, len, ok ? "OK" : "BAD");
  return ok;
}

int
main (void)
{
  mbox_t* mb = (mbox_t*)mmap ((void*)TPC_VA, TPC_MAP, PROT_READ | PROT_WRITE,
                              MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if ((void*)mb == MAP_FAILED)
    {
      printf (TPC_TAG "mmap failed\n");
      return -1;
    }
  mb->full = 0u;
  mb->seq  = 0u;
  mb->stop = 0u;

  printf (TPC_TAG "pid=%d cpu=%d: producer thread -> mailbox -> consumer\n", getpid (),
          sched_getcpu () & 1);

  uint32_t good = 0u;
  int      tid  = sys_thread_create (producer_thread, mb);
  if (tid >= 0)
    {
      /* Two threads: this one consumes while the worker produces. */
      for (uint32_t s = 1u; s <= TPC_COUNT; ++s)
        {
          int r = consume (mb, s, 1);
          if (r < 0)
            break;
          good += (uint32_t)r;
        }
      mb->stop = 1u; /* in case the consumer gave up early */
      if (sys_thread_join (tid) != 0)
        printf (TPC_TAG "producer thread failed\n");
    }
  else
    {
      /* No threads (guest ISA on Core 1): take turns in this thread. */
      printf (TPC_TAG "no threads here (guest): one thread alternates\n");
      for (uint32_t s = 1u; s <= TPC_COUNT && !sys_should_stop (); ++s)
        if (produce (mb, s, 0) == 0 && consume (mb, s, 0) == 1)
          good++;
    }

  printf (TPC_TAG "received %lu/%u %s\n", (unsigned long)good, TPC_COUNT,
          good == TPC_COUNT ? "OK" : "FAIL");
  munmap ((void*)mb, TPC_MAP);
  return (good == TPC_COUNT) ? (int)(0x20u + good) : -2;
}
