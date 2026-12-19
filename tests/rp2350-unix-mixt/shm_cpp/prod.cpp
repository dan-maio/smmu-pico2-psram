/*
 * prod.cpp - ARM single producer for the portable C++ shared-memory example.
 *
 * Opens "shmcpp", optionally waits argv[1] milliseconds (default 0), publishes
 * one request to the RISC-V consumer, and waits for its reply:
 *   "ok, received"       the consumer received the request in time
 *   "!ok, not received"  the consumer's short receive timeout expired first
 *
 * Builds as shm_cpp_prod-arm.elf with CMake and as build/host/bin/
 * shm_cpp_prod_arm on Linux.
 */
#include "shm_cpp.h"

int
main (int argc, char** argv)
{
  using namespace shm_cpp;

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

  for (uint32_t elapsed = 0u; elapsed < delay_ms && !sys_should_stop ();
       elapsed += kPollMs)
    usleep (kPollMs * 1000u);
  if (sys_should_stop ())
    {
      finish (sh);
      return 3;
    }

  char request[64];
  snprintf (request, sizeof request, "ARM->RV request pid=%d", getpid ());
  copy_out (sh->request, sizeof sh->request, request);
  publish (&sh->req_seq);
  printf ("[SHM-CPP PROD] sent '%s'\n", request);

  const bool got = wait_seq (&sh->ack_seq, 1u, kProducerReplyTimeout);
  if (!got)
    {
      printf ("[SHM-CPP PROD] no reply (timeout)\n");
      finish (sh);
      return 2;
    }

  fence ();
  const uint32_t kind = sh->reply_kind;
  char           reply[64];
  copy_in (sh->reply, sizeof sh->reply, reply);
  const bool valid = str_eq (reply, kReplyOkText)
                     || str_eq (reply, kReplyTimeoutText);
  printf ("[SHM-CPP PROD] reply kind=%lu: '%s'\n",
          static_cast<unsigned long> (kind), reply);
  finish (sh);
  return valid ? 0 : 2;
}
