/*
 * shm_cpp.h - Portable C++ shared-memory channel for the ARM -> RISC-V
 *              producer/consumer example (shm_cpp/prod.cpp and cons.cpp).
 *
 * The same header builds on the RP2350 with libunix (unix.h) and on host
 * Linux with the host portability shim (../host/unix_host.h).  The shared
 * region lives in the named POSIX shared-memory segment "shmcpp".
 *
 * Protocol loop:
 *   producer publishes request seq 1, 2, ...; consumer waits up to its short
 *   timeout for each seq and publishes one reply (ack_seq 1, 2, ...):
 *     "ok, received"       request arrived before the timeout
 *     "!ok, not received"  the short timeout expired first
 *   Either side exits when it sends or receives 'x' (or is killed).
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
  constexpr uint32_t kReplyExit    = 3u;

  constexpr const char* kReplyOkText      = "ok, received";
  constexpr const char* kReplyTimeoutText = "!ok, not received";
  constexpr const char* kExitText         = "x";

  constexpr uint32_t kConsumerTimeoutMs    = 1000u;
  constexpr uint32_t kProducerReplyTimeout = 5000u;
  constexpr uint32_t kSendIntervalMs       = 100u;
  constexpr uint32_t kPollMs               = 10u;

  struct Shared
  {
    volatile uint32_t joined;     /* apps that opened the segment */
    volatile uint32_t left;       /* apps that finished */
    volatile uint32_t req_seq;    /* producer: requests published so far */
    volatile uint32_t ack_seq;    /* consumer: replies published so far */
    volatile uint32_t reply_kind; /* kReplyOk / kReplyTimeout / kReplyExit */
    volatile char     request[128];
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

  /* Exit token: 'x' (or 'X') anywhere in a sent/received message. */
  inline bool
  has_exit_token (const char* text)
  {
    for (const char* p = text; p && *p != '\0'; ++p)
      if (*p == 'x' || *p == 'X')
        return true;
    return false;
  }

  inline bool
  key_wants_exit (void)
  {
    const int c = sys_getc_nonblock ();
    return c == 'x' || c == 'X';
  }

#ifdef __linux__
  /* RAII guard: put a host terminal in non-canonical mode and restore it
   * when the app returns (a pipe/stdin redirect is left untouched). */
  struct HostStdinGuard
  {
    HostStdinGuard () { host_stdin_raw (); }
    ~HostStdinGuard () { host_stdin_restore (); }
  };
#endif

  inline uint32_t
  parse_ms (const char* text, uint32_t fallback)
  {
    if (!text || *text == '\0')
      return fallback;
    uint32_t v = 0u;
    const char* p = text;
    while (*p >= '0' && *p <= '9')
      {
        v = v * 10u + static_cast<uint32_t> (*p - '0');
        ++p;
      }
    return v;
  }

  inline void
  poll_sleep (void)
  {
    usleep (kPollMs * 1000u);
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
        poll_sleep ();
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
