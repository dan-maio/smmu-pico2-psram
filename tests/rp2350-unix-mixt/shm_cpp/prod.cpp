/*
 * prod.cpp - ARM single producer for the portable C++ shared-memory example.
 *
 * Opens "shmcpp" and loops:
 *   - waits optional argv[1] milliseconds before the first request (default 0);
 *   - publishes a numbered request (argv[1] delay only affects start-up);
 *   - waits for the RISC-V consumer's reply and prints it;
 *   - repeats, with an inter-message pause, until 'x' is typed into this
 *     producer (send path) or received from the consumer (receive path), or
 *     the process is stopped/killed.
 *
 * The consumer replies "ok, received" or, if its short timeout expired,
 * "!ok, not received"; the reply "x" ends the loop.
 *
 * Builds as shm_cpp_prod-arm.elf with CMake and as build/host/bin/
 * shm_cpp_prod_arm on Linux.
 */
#include "shm_cpp.h"

int
main (int argc, char** argv)
{
  using namespace shm_cpp;
#ifdef __linux__
  HostStdinGuard host_stdin;
#endif

  const uint32_t delay_ms = (argc > 1) ? parse_ms (argv[1], 0u) : 0u;
  Shared*        sh       = open ();
  if (sh == nullptr)
    {
      printf ("[SHM-CPP PROD] shm_open failed\n");
      return 1;
    }
  (void)sys_atomic_add (&sh->joined, 1u);
  printf ("[SHM-CPP PROD] pid=%d cpu=%d ready (delay=%lu ms)\n", getpid (),
          sched_getcpu () & 1, static_cast<unsigned long> (delay_ms));
#ifdef __linux__
  fflush (stdout);
#endif

  for (uint32_t elapsed = 0u; elapsed < delay_ms && !sys_should_stop ();
       elapsed += kPollMs)
    poll_sleep ();
  if (sys_should_stop ())
    {
      finish (sh);
      return 3;
    }

  uint32_t seq = 0u;
  while (!sys_should_stop ())
    {
      const bool send_exit = key_wants_exit ();
      ++seq;
      char request[128];
      if (send_exit)
        copy_out (sh->request, sizeof sh->request, kExitText);
      else
        {
          snprintf (request, sizeof request, "ARM->RV msg %lu",
                    static_cast<unsigned long> (seq));
          copy_out (sh->request, sizeof sh->request, request);
        }
      publish (&sh->req_seq);
      if (send_exit)
        printf ("[SHM-CPP PROD] sent 'x' (exit requested)\n");
      else
        printf ("[SHM-CPP PROD] sent '%s'\n", request);

      const bool got = wait_seq (&sh->ack_seq, seq, kProducerReplyTimeout);
      if (!got)
        {
          printf ("[SHM-CPP PROD] no reply (timeout)\n");
          if (send_exit)
            break;
          continue;
        }

      fence ();
      const uint32_t kind = sh->reply_kind;
      char           reply[64];
      copy_in (sh->reply, sizeof sh->reply, reply);
      printf ("[SHM-CPP PROD] reply kind=%lu: '%s'\n",
              static_cast<unsigned long> (kind), reply);
#ifdef __linux__
      fflush (stdout);
#endif
      if (send_exit || kind == kReplyExit || has_exit_token (reply))
        break;

      for (uint32_t elapsed = 0u; elapsed < kSendIntervalMs;
           elapsed += kPollMs)
        {
          if (sys_should_stop ())
            break;
          poll_sleep ();
        }
    }

  finish (sh);
  return 0;
}
