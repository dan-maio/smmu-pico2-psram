/*
 * tpc.c - Thread producer/consumer test app: TPC.BIN (ARM) and TPC-RV.BIN
 *         (Hazard3 RISC-V), from this one source.
 *
 * Two threads of one process talk through a mailbox in the process's own
 * virtual memory (0x60000000):
 *   - the worker thread (producer) writes TPC_COUNT strings of exactly
 *     20 characters, "PING-0001-FROM-CPU0!" ... ("0001" = sequence number,
 *     "0" = the CPU it ran on);
 *   - the main thread (consumer) waits for each one, checks its length and
 *     sequence number, prints it and empties the mailbox.
 * The mailbox flag `full` is changed only with sys->atomic_add(), which is
 * coherent across both cores (and both ISAs).
 *
 * Threads exist only for apps of the root's ISA (TPC.BIN on the ARM root,
 * TPC-RV.BIN on the RISC-V root). Run as a guest on Core 1, thread_create()
 * returns -1: the app then alternates producer and consumer in one thread,
 * so the same binary still runs and checks the mailbox.
 *
 * Exit code: 0x20 + messages received when all are right, negative on error.
 * Rules for every app: no libc, no global or static variables (.data/.bss
 * are discarded by the linker script), position-independent code.
 */

#include "unix_abi.h"
#ifdef __riscv
#include "rv_bridge.h" /* URV3_MAGIC */
#define TPC_MAGIC URV3_MAGIC
#define TPC_TAG   "[TPC-RV] "
#else
#define TPC_MAGIC UPIC_MAGIC
#define TPC_TAG   "[TPC] "
#endif

#define TPC_COUNT   10u          /* messages to send */
#define TPC_MSG_LEN 20u          /* characters per message */
#define TPC_VA      0x60000000u  /* where the mailbox is mapped */
#define TPC_MAP     4096u        /* one page */
#define TPC_WAIT_MS 2000u        /* give up after this long without progress */

int app_entry (const unix_api_t* sys, uint32_t arg);

/* 16-byte header at offset 0: the loader checks the magic and jumps to
 * entry_offset. app_entry comes right after it (.text.app_entry). */
__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = { TPC_MAGIC, 16u, 0u, 0u };

/* The mailbox, in the mapped page (shared by all threads of the process). */
typedef struct
{
  volatile uint32_t full;   /* 0 = empty, 1 = a message waits */
  volatile uint32_t seq;    /* sequence number of the message */
  volatile uint32_t stop;   /* consumer -> producer: give up */
  volatile char     msg[TPC_MSG_LEN + 1u];
} mbox_t;

/* ---- small helpers (no libc) ---- */

static unsigned
cat (char* d, unsigned p, const char* s)
{
  while (*s)
    d[p++] = *s++;
  return p;
}

static unsigned
cat_dec (char* d, unsigned p, uint32_t v, unsigned width)
{
  char     t[10];
  unsigned n = 0u;
  do
    {
      t[n++] = (char)('0' + v % 10u);
      v /= 10u;
    }
  while (v != 0u || n < width);
  while (n)
    d[p++] = t[--n];
  return p;
}

static uint32_t
flag_get (const unix_api_t* sys, volatile uint32_t* f)
{
  return sys->atomic_add (f, 0u); /* atomic read */
}

/* ---- producer: one message ---- */

/* Returns 0 when sent, -1 when the mailbox stayed full too long. */
static int
produce (const unix_api_t* sys, mbox_t* mb, uint32_t seq, int may_wait)
{
  uint32_t waited = 0u;
  while (flag_get (sys, &mb->full) != 0u)
    {
      if (!may_wait || mb->stop || sys->should_stop () || waited >= TPC_WAIT_MS)
        return -1;
      sys->sleep_ms (1u);
      waited++;
    }

  /* "PING-0001-FROM-CPU0!" = 4+1+4+1+4+1+4+1 = 20 characters */
  char     m[TPC_MSG_LEN + 1u];
  unsigned p = cat (m, 0u, "PING-");
  p          = cat_dec (m, p, seq, 4u);
  p          = cat (m, p, "-FROM-CPU");
  p          = cat_dec (m, p, sys->getcpu () & 1u, 1u);
  m[p++]     = '!';
  m[p]       = '\0';

  for (unsigned i = 0u; i <= TPC_MSG_LEN; ++i)
    mb->msg[i] = m[i];
  mb->seq = seq;
  (void)sys->atomic_add (&mb->full, 1u); /* publish: the consumer may read */
  return 0;
}

/* The worker thread: produces TPC_COUNT messages. The kernel gives it
 * `sys`; `arg` is the mailbox address (in the shared mapped page). */
static int
producer_thread (const unix_api_t* sys, uint32_t arg)
{
  mbox_t* mb = (mbox_t*)(uintptr_t)arg;
  for (uint32_t s = 1u; s <= TPC_COUNT; ++s)
    if (produce (sys, mb, s, 1) != 0)
      return -1;
  return 0;
}

/* ---- consumer: one message ---- */

/* Returns 1 when a right message was received, 0 when it was wrong,
 * -1 when none came in time. */
static int
consume (const unix_api_t* sys, mbox_t* mb, uint32_t want, int may_wait)
{
  uint32_t waited = 0u;
  while (flag_get (sys, &mb->full) == 0u)
    {
      if (!may_wait || sys->should_stop () || waited >= TPC_WAIT_MS)
        return -1;
      sys->sleep_ms (1u);
      waited++;
    }

  char     got[TPC_MSG_LEN + 1u];
  unsigned len = 0u;
  while (len <= TPC_MSG_LEN && (got[len] = mb->msg[len]) != '\0')
    len++;
  got[TPC_MSG_LEN] = '\0';
  uint32_t seq     = mb->seq;
  (void)sys->atomic_add (&mb->full, (uint32_t)-1); /* mailbox empty again */

  int      ok = (len == TPC_MSG_LEN && seq == want);
  char     line[80];
  unsigned p = cat (line, 0u, TPC_TAG "cons cpu=");
  p          = cat_dec (line, p, sys->getcpu () & 1u, 1u);
  p          = cat (line, p, " got #");
  p          = cat_dec (line, p, seq, 1u);
  p          = cat (line, p, " '");
  p          = cat (line, p, got);
  p          = cat (line, p, "' len=");
  p          = cat_dec (line, p, len, 1u);
  p          = cat (line, p, ok ? " OK\n" : " BAD\n");
  line[p]    = '\0';
  sys->puts (line);
  return ok;
}

/* ---- entry ---- */

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  (void)arg; /* the shell always passes 0x42 */

  mbox_t* mb = (mbox_t*)sys->mmap ((void*)TPC_VA, TPC_MAP, U_PROT_RW,
                                   U_MAP_ANON | U_MAP_FIXED);
  if ((void*)mb == U_MAP_FAILED)
    {
      sys->puts (TPC_TAG "mmap failed\n");
      return -1;
    }
  mb->full = 0u;
  mb->seq  = 0u;
  mb->stop = 0u;

  char     line[64];
  unsigned p = cat (line, 0u, TPC_TAG "pid=");
  p          = cat_dec (line, p, sys->getpid (), 1u);
  p          = cat (line, p, " cpu=");
  p          = cat_dec (line, p, sys->getcpu () & 1u, 1u);
  p          = cat (line, p, ": producer thread -> mailbox -> consumer\n");
  line[p]    = '\0';
  sys->puts (line);

  uint32_t good = 0u;
  int      tid  = sys->thread_create (producer_thread, (uint32_t)(uintptr_t)mb);
  if (tid >= 0)
    {
      /* Two threads: this one consumes while the worker produces. */
      for (uint32_t s = 1u; s <= TPC_COUNT; ++s)
        {
          int r = consume (sys, mb, s, 1);
          if (r < 0)
            break;
          good += (uint32_t)r;
        }
      mb->stop = 1u; /* in case the consumer gave up early */
      if (sys->thread_join (tid) != 0)
        sys->puts (TPC_TAG "producer thread failed\n");
    }
  else
    {
      /* No threads (guest ISA on Core 1): take turns in this thread. */
      sys->puts (TPC_TAG "no threads here (guest): one thread alternates\n");
      for (uint32_t s = 1u; s <= TPC_COUNT && !sys->should_stop (); ++s)
        if (produce (sys, mb, s, 0) == 0 && consume (sys, mb, s, 0) == 1)
          good++;
    }

  p       = cat (line, 0u, TPC_TAG "received ");
  p       = cat_dec (line, p, good, 1u);
  p       = cat (line, p, "/");
  p       = cat_dec (line, p, TPC_COUNT, 1u);
  p       = cat (line, p, good == TPC_COUNT ? " OK\n" : " FAIL\n");
  line[p] = '\0';
  sys->puts (line);

  sys->munmap ((void*)mb, TPC_MAP);
  return (good == TPC_COUNT) ? (int)(0x20u + good) : -2;
}
