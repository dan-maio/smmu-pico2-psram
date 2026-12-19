/*
 * cons.cpp - RISC-V consumer for the portable C++ shared-memory example.
 *
 * Opens "shmcpp" and loops:
 *   - waits up to argv[1] milliseconds (default 1000 ms) for the next request;
 *   - publishes "ok, received" on a received request, or "!ok, not received"
 *     if the short timeout expired;
 *   - exits when the request contains 'x' (received exit) or when 'x' is
 *     typed into this consumer (send path), or when stopped/killed.
 *
 * Builds as shm_cpp_cons-riscv.elf with CMake and as build/host/bin/
 * shm_cpp_cons_riscv on Linux.
 */
#include "shm_cpp.h"

int
main (int argc, char** argv)
{
  using namespace shm_cpp;
#ifdef __linux__
  HostStdinGuard host_stdin;
#endif

  const uint32_t timeout_ms
      = (argc > 1) ? parse_ms (argv[1], kConsumerTimeoutMs)
                   : kConsumerTimeoutMs;
  Shared* sh = open ();
  if (sh == nullptr)
    {
      printf ("[SHM-CPP CONS] shm_open failed\n");
      return 1;
    }
  (void)sys_atomic_add (&sh->joined, 1u);
  printf ("[SHM-CPP CONS] pid=%d cpu=%d ready (timeout=%lu ms)\n", getpid (),
          sched_getcpu () & 1, static_cast<unsigned long> (timeout_ms));
#ifdef __linux__
  fflush (stdout);
#endif

  uint32_t acked = 0u;
  while (!sys_should_stop ())
    {
      const uint32_t want     = acked + 1u;
      bool           got      = false;
      bool           send_x   = false;
      uint32_t       elapsed  = 0u;
      while (!sys_should_stop ())
        {
          if (key_wants_exit ())
            {
              send_x = true;
              break;
            }
          if (sys_atomic_add (&sh->req_seq, 0u) >= want)
            {
              got = true;
              fence ();
              break;
            }
          if (elapsed >= timeout_ms)
            break;
          poll_sleep ();
          elapsed += kPollMs;
        }
      if (sys_should_stop ())
        break;

      const char*    reply = kReplyOkText;
      uint32_t       kind  = kReplyOk;
      if (send_x)
        {
          reply = kExitText;
          kind  = kReplyExit;
          printf ("[SHM-CPP CONS] 'x' typed: sending exit reply\n");
        }
      else if (got)
        {
          char request[128];
          copy_in (sh->request, sizeof sh->request, request);
          printf ("[SHM-CPP CONS] received '%s'\n", request);
          if (has_exit_token (request))
            {
              reply = kExitText;
              kind  = kReplyExit;
            }
        }
      else
        {
          reply = kReplyTimeoutText;
          kind  = kReplyTimeout;
          printf ("[SHM-CPP CONS] timeout after %lu ms: no message\n",
                  static_cast<unsigned long> (timeout_ms));
        }

      copy_out (sh->reply, sizeof sh->reply, reply);
      sh->reply_kind = kind;
      publish (&sh->ack_seq);
      ++acked;
      printf ("[SHM-CPP CONS] sent reply '%s'\n", reply);
#ifdef __linux__
      fflush (stdout);
#endif
      if (kind == kReplyExit)
        break;
    }

  finish (sh);
  return 0;
}
