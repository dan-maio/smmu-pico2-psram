/*
 * tpc_split.c - TPC-SPLIT: a sender app and a receiver app (two separate
 *               processes) talking through two mailboxes in a named shared
 *               memory region. One source, four apps:
 *
 *     TSND.BIN     sender,   ARM        (-DTPCS_SENDER)
 *     TRCV.BIN     receiver, ARM
 *     TSND-RV.BIN  sender,   RISC-V     (-DTPCS_SENDER)
 *     TRCV-RV.BIN  receiver, RISC-V
 *
 * Any pair works: 2 ARM, 2 RISC-V, or 1 ARM + 1 RISC-V, on either root,
 * e.g. `spawn TSND.BIN TRCV-RV.BIN`. A guest app (the other ISA than the
 * root's) runs on Core 1; shared memory works across ISAs.
 *
 * The region "tpcs" (4 KB, sys->shm_open) holds two mailboxes:
 *   mbox[0]  sender -> receiver: "PING-0001-FROM-ARM-0"
 *   mbox[1]  receiver -> sender: "PONG-0001-FROM-HZ3-1"
 * (20 characters: kind, round, ISA = ARM or HZ3 (Hazard3), CPU.)
 * Ping-pong, TPCS_ROUNDS rounds: the sender puts a PING in mbox[0] and
 * waits for the PONG in mbox[1]; the receiver waits for the PING, checks
 * it, and answers with the PONG of the same round. Each side checks the
 * length, the kind and the round of what it gets.
 *
 * Each mailbox flag `full` is changed only with sys->atomic_add(), atomic
 * across cores and ISAs. The last app to leave unlinks the region, so the
 * next run starts from a zeroed one; after a `kill`, remove it by hand with
 * `shm rm tpcs`.
 *
 * Exit code: TSND 0x30 + good rounds, TRCV 0x40 + good rounds (0x3a / 0x4a
 * when all 10 are right), negative on error.
 */

#include "unix_abi.h"
#ifdef __riscv
#include "rv_bridge.h" /* URV3_MAGIC */
#define TPCS_MAGIC URV3_MAGIC
#define TPCS_ISA   "HZ3"
#define TPCS_SUFX  "-RV] "
#else
#define TPCS_MAGIC UPIC_MAGIC
#define TPCS_ISA   "ARM"
#define TPCS_SUFX  "] "
#endif

#ifdef TPCS_SENDER
#define TPCS_TAG   "[TSND" TPCS_SUFX
#define TPCS_EXIT  0x30u
#else
#define TPCS_TAG   "[TRCV" TPCS_SUFX
#define TPCS_EXIT  0x40u
#endif

#define TPCS_ROUNDS   10u
#define TPCS_MSG_LEN  20u
#define TPCS_SHM      "tpcs"
#define TPCS_SHM_SIZE 4096u
#define TPCS_FIRST_MS 15000u /* the other app may be started later */
#define TPCS_WAIT_MS  2000u  /* then, at most this between messages */

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = { TPCS_MAGIC, 16u, 0u, 0u };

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

/* ---- helpers (no libc) ---- */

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

/* Wait until mailbox `m` has `full == want`. 0 = yes, -1 = timeout/stop. */
static int
wait_full (const unix_api_t* sys, mbox_t* m, uint32_t want, uint32_t max_ms)
{
  for (uint32_t ms = 0u; sys->atomic_add (&m->full, 0u) != want; ++ms)
    {
      if (sys->should_stop () || ms >= max_ms)
        return -1;
      sys->sleep_ms (1u);
    }
  return 0;
}

/* Put "<kind>-<round>-FROM-<ISA>-<cpu>" (20 chars) into an empty mailbox. */
static int
send (const unix_api_t* sys, mbox_t* m, const char* kind, uint32_t round,
      uint32_t max_ms)
{
  if (wait_full (sys, m, 0u, max_ms) != 0)
    return -1;
  char     t[TPCS_MSG_LEN + 1u];
  unsigned p = cat (t, 0u, kind);              /* 4 */
  t[p++]     = '-';                            /* 5 */
  p          = cat_dec (t, p, round, 4u);      /* 9 */
  p          = cat (t, p, "-FROM-" TPCS_ISA "-"); /* 19 */
  p          = cat_dec (t, p, sys->getcpu () & 1u, 1u); /* 20 */
  t[p]       = '\0';
  for (unsigned i = 0u; i <= TPCS_MSG_LEN; ++i)
    m->msg[i] = t[i];
  m->seq = round;
  (void)sys->atomic_add (&m->full, 1u); /* publish */
  return 0;
}

/* Take the message out of a full mailbox and check it.
 * 1 = right, 0 = wrong, -1 = none in time. */
static int
receive (const unix_api_t* sys, mbox_t* m, const char* kind, uint32_t round,
         uint32_t max_ms)
{
  if (wait_full (sys, m, 1u, max_ms) != 0)
    return -1;
  char     got[TPCS_MSG_LEN + 1u];
  unsigned len = 0u;
  while (len <= TPCS_MSG_LEN && (got[len] = m->msg[len]) != '\0')
    len++;
  got[TPCS_MSG_LEN] = '\0';
  uint32_t seq      = m->seq;
  (void)sys->atomic_add (&m->full, (uint32_t)-1); /* empty again */

  int ok = (len == TPCS_MSG_LEN && seq == round);
  for (unsigned i = 0u; i < 4u; ++i)
    ok = ok && got[i] == kind[i];

  char     line[80];
  unsigned p = cat (line, 0u, TPCS_TAG "cpu=");
  p          = cat_dec (line, p, sys->getcpu () & 1u, 1u);
  p          = cat (line, p, " got #");
  p          = cat_dec (line, p, seq, 1u);
  p          = cat (line, p, " '");
  p          = cat (line, p, got);
  p          = cat (line, p, ok ? "' OK\n" : "' BAD\n");
  line[p]    = '\0';
  sys->puts (line);
  return ok;
}

/* ---- entry ---- */

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  (void)arg;

  shared_t* sh = (shared_t*)sys->shm_open (TPCS_SHM, TPCS_SHM_SIZE, U_SHM_CREAT);
  if (!sh)
    {
      sys->puts (TPCS_TAG "shm_open failed\n");
      return -1;
    }
  uint32_t first = sys->atomic_add (&sh->joined, 1u) == 0u;

  char     line[72];
  unsigned p = cat (line, 0u, TPCS_TAG "pid=");
  p          = cat_dec (line, p, sys->getpid (), 1u);
  p          = cat (line, p, " cpu=");
  p          = cat_dec (line, p, sys->getcpu () & 1u, 1u);
  p          = cat (line, p, first ? " shm 'tpcs' created, waiting for the other app\n"
                                   : " shm 'tpcs' opened\n");
  line[p]    = '\0';
  sys->puts (line);

  uint32_t good = 0u;
  for (uint32_t r = 1u; r <= TPCS_ROUNDS; ++r)
    {
      uint32_t max_ms = (r == 1u) ? TPCS_FIRST_MS : TPCS_WAIT_MS;
      int      rc;
#ifdef TPCS_SENDER
      if (send (sys, &sh->mbox[0], "PING", r, max_ms) != 0)
        break;
      rc = receive (sys, &sh->mbox[1], "PONG", r, max_ms);
#else
      rc = receive (sys, &sh->mbox[0], "PING", r, max_ms);
      if (rc >= 0 && send (sys, &sh->mbox[1], "PONG", r, max_ms) != 0)
        rc = -1;
#endif
      if (rc < 0)
        break;
      good += (uint32_t)rc;
    }

  p       = cat (line, 0u, TPCS_TAG);
  p       = cat_dec (line, p, good, 1u);
  p       = cat (line, p, "/");
  p       = cat_dec (line, p, TPCS_ROUNDS, 1u);
  p       = cat (line, p, good == TPCS_ROUNDS ? " rounds OK\n" : " rounds FAIL\n");
  line[p] = '\0';
  sys->puts (line);

  /* The last one out removes the region (next run starts zeroed). */
  uint32_t last = sys->atomic_add (&sh->left, 1u) + 1u
                  >= sys->atomic_add (&sh->joined, 0u);
  (void)sys->shm_close (TPCS_SHM);
  if (last)
    (void)sys->shm_unlink (TPCS_SHM);

  return (good == TPCS_ROUNDS) ? (int)(TPCS_EXIT + good) : -2;
}
