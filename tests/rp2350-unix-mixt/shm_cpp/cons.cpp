/*
 * cons.cpp - RISC-V consumer for the portable C++ shared-memory example.
 *
 * Opens "shmcpp", waits up to argv[1] milliseconds (default 1000 ms) for the
 * ARM producer's request, and publishes one reply:
 *   "ok, received"       a request arrived before the timeout
 *   "!ok, not received"  the short timeout expired with no request
 *
 * Builds as shm_cpp_cons-riscv.elf with CMake and as build/host/bin/
 * shm_cpp_cons_riscv on Linux.
 */
#include "shm_cpp.h"

int
main (int argc, char** argv)
{
  using namespace shm_cpp;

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

  bool got = wait_seq (&sh->req_seq, 1u, timeout_ms);
  if (sys_should_stop ())
    {
      finish (sh);
      return 3;
    }

  char request[64] = "";
  if (got)
    {
      fence ();
      copy_in (sh->request, sizeof sh->request, request);
      if (request[0] == '\0')
        got = false;
      else
        printf ("[SHM-CPP CONS] received '%s'\n", request);
    }
  if (!got)
    printf ("[SHM-CPP CONS] timeout after %lu ms: no message\n",
            static_cast<unsigned long> (timeout_ms));

  const char*    reply = got ? kReplyOkText : kReplyTimeoutText;
  const uint32_t kind  = got ? kReplyOk : kReplyTimeout;
  copy_out (sh->reply, sizeof sh->reply, reply);
  sh->reply_kind = kind;
  publish (&sh->ack_seq);
  printf ("[SHM-CPP CONS] sent reply '%s'\n", reply);

  finish (sh);
  return 0;
}
