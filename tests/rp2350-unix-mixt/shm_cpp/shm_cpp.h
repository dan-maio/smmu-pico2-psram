/*
 * shm_cpp.h - Portable C++ shared-memory channel for the ARM -> RISC-V
 *              producer/consumer example (shm_cpp/prod.cpp and cons.cpp).
 *
 * The same header builds on the RP2350 with libunix (unix.h) and on host
 * Linux with the host portability shim (../host/unix_host.h).  The shared
 * region lives in the named POSIX shared-memory segment "shmcpp"; the
 * consumer waits for a request with a short timeout and replies with
 * "ok, received" or "!ok, not received".
 */
#ifndef RP2350_SHM_CPP_H_
#define RP2350_SHM_CPP_H_

#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

namespace shm_cpp
{
  constexpr const char* kName = "shmcpp";
  constexpr size_t      kSize = 4096u;

  constexpr uint32_t kReplyOk      = 1u;
  constexpr uint32_t kReplyTimeout = 2u;

  constexpr const char* kReplyOkText      = "ok, received";
  constexpr const char* kReplyTimeoutText = "!ok, not received";

  constexpr uint32_t kConsumerTimeoutMs    = 1000u;
  constexpr uint32_t kProducerReplyTimeout = 5000u;
  constexpr uint32_t kPollMs               = 10u;

  struct Shared
  {
    volatile uint32_t joined;     /* apps that opened the segment */
    volatile uint32_t left;       /* apps that finished */
    volatile uint32_t req_seq;    /* producer -> consumer request published */
    volatile uint32_t ack_seq;    /* consumer -> producer reply published */
    volatile uint32_t reply_kind; /* kReplyOk / kReplyTimeout */
    volatile char     request[64];
    volatile char     reply[64];
  };

  static_assert (sizeof (Shared) <= kSize,
                 "shm_cpp::Shared must fit in the shared segment");

  inline void
  fence (void)
  {
    __atomic_thread_fence (__ATOMIC_SEQ_CST);
  }

  inline Shared*
  open (void)
  {
    return static_cast<Shared*> (sys_shm_open (kName, kSize, SHM_CREAT));
  }

  inline void
  copy_out (volatile char* dst, size_t cap, const char* src)
  {
    size_t i = 0u;
    while (i + 1u < cap && src[i] != '\0')
      {
        dst[i] = src[i];
        ++i;
      }
    dst[i] = '\0';
  }

  inline void
  copy_in (const volatile char* src, size_t cap, char* dst)
  {
    size_t i = 0u;
    while (i + 1u < cap && src[i] != '\0')
      {
        dst[i] = src[i];
        ++i;
      }
    dst[i] = '\0';
  }

  inline bool
  str_eq (const char* a, const char* b)
  {
    while (*a != '\0' && *a == *b)
      {
        ++a;
        ++b;
      }
    return *a == *b;
  }

  inline uint32_t
  parse_ms (const char* text, uint32_t fallback)
  {
    if (!text || *text == '\0')
      return fallback;
    uint32_t v = 0u;
    for (const char* p = text; *p >= '0' && *p <= '9'; ++p)
      v = v * 10u + static_cast<uint32_t> (*p - '0');
    return v;
  }

  /* Wait until *seq >= want, polling with usleep; stop/kill ends the wait. */
  inline bool
  wait_seq (volatile uint32_t* seq, uint32_t want, uint32_t timeout_ms)
  {
    uint32_t elapsed = 0u;
    for (;;)
      {
        if (sys_atomic_add (seq, 0u) >= want)
          {
            fence ();
            return true;
          }
        if (sys_should_stop () || elapsed >= timeout_ms)
          return false;
        usleep (kPollMs * 1000u);
        elapsed += kPollMs;
      }
  }

  inline void
  publish (volatile uint32_t* seq)
  {
    fence ();
    (void)sys_atomic_add (seq, 1u);
    fence ();
  }

  /* Close the region; the last app out unlinks it so the next run starts
   * from a fresh zeroed segment. */
  inline void
  finish (Shared* sh)
  {
    const uint32_t joined = sys_atomic_add (&sh->joined, 0u);
    const uint32_t left   = sys_atomic_add (&sh->left, 1u) + 1u;
    (void)sys_shm_close (kName);
    if (left >= joined)
      (void)sys_shm_unlink (kName);
  }
} // namespace shm_cpp

#endif /* RP2350_SHM_CPP_H_ */
