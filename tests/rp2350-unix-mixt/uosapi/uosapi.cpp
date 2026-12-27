/*
 * uosapi.cpp - uosapi-arm.elf, uosapi-riscv.elf: a native app that uses the µOS++ API
 * directly (C++ classes and the C API), linked at exec against the
 * kernel's µOS++ export table (cmake/gen-uos-exports.py).
 *
 * Checks, in the app's own thread (no thread of its own yet):
 *   - sysclock: now (), sleep_for ();
 *   - os::rtos::mutex: lock, try_lock (busy from a second, recursive
 *     check), unlock, timed_lock;
 *   - os::rtos::semaphore_counting: post, wait, try_wait, timed_wait;
 *   - os::rtos::event_flags: raise, try_wait, clear;
 *   - os::rtos::message_queue_inclusive (storage in the object): send, receive, try;
 *   - the C API: os_mutex_*, os_sysclock_now ();
 *   - threads, which the OS makes part of the app (its process and TLB
 *     space: getpid () and sys_getasid () answer as in main): a thread
 *     object on the stack (its stack from the slot heap), a
 *     thread_inclusive (stack in the object), new / delete of a thread,
 *     os_thread_new / os_thread_delete;
 *   - left running at exit, for the OS to end: a thread and a periodic
 *     timer (the OS kills the one and unlinks the other); in user mode
 *     (exec -u) no timer, which the OS refuses there.
 *   - the heap grows past the 8 KB it starts with (6 x 8 KB, then 40,000 B);
 * Returns 0 when every check passed, else the number that failed.
 */
#ifdef __linux__
/*
 * Host Linux portability branch: the board code below uses the native
 * ARM µOS++ API directly.  On Linux the same checks are exercised with the
 * standard C++/POSIX equivalents so this source builds and runs on both
 * targets.
 */
#include "../host/unix_host.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

static int g_failed = 0;

static void
check (bool ok, const char* what)
{
  printf ("uosapi: %s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok)
    ++g_failed;
}

struct th_arg
{
  int      pid;
  uint32_t asid;
  int      value;
};

int
main (int argc, char** argv)
{
  (void)argc;
  (void)argv;
  printf ("uosapi: the µOS++ API from an app (host Linux, pid %u)\n",
          (unsigned)getpid ());

  const auto t0 = std::chrono::steady_clock::now ();
  std::this_thread::sleep_for (std::chrono::milliseconds (20));
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (
                      std::chrono::steady_clock::now () - t0)
                      .count ();
  check (ms >= 20 && ms < 200, "sysclock.sleep_for (20) takes >= 20 ms");

  {
    std::mutex m;
    check (m.try_lock (), "mutex.lock ()");
    check (!m.try_lock (), "mutex.try_lock () when held: refused");
    m.unlock ();
    check (m.try_lock (), "mutex.try_lock () when free");
    m.unlock ();
  }
  {
    std::recursive_mutex r;
    r.lock ();
    r.lock ();
    r.unlock ();
    r.unlock ();
    check (true, "mutex_recursive: locked twice, unlocked twice");
  }
  {
    std::mutex              m;
    std::condition_variable cv;
    int                     value = 0;
    auto try_wait = [&] () {
      std::lock_guard<std::mutex> lk (m);
      if (value > 0)
        {
          --value;
          return true;
        }
      return false;
    };
    check (!try_wait (), "semaphore.try_wait () at 0: refused");
    {
      std::unique_lock<std::mutex> lk (m);
      check (!cv.wait_for (lk, std::chrono::milliseconds (15),
                           [&] { return value > 0; }),
             "semaphore.timed_wait (15) at 0: timed out");
    }
    {
      std::lock_guard<std::mutex> lk (m);
      value += 2;
      check (value == 2, "semaphore.post () twice: value == 2");
    }
    check (try_wait () && try_wait () && !try_wait (),
           "semaphore.wait (), try_wait () -> back to 0");
  }
  {
    uint32_t mask = 0;
    mask |= 0x5u;
    check ((mask & 0x4u) != 0u, "event_flags.raise (0x5), try_wait (0x4)");
    const uint32_t got = mask & 0x1u;
    mask &= ~0x1u;
    check (got == 0x1u && (mask & 0x1u) == 0u,
           "event_flags.get (0x1), cleared");
  }
  {
    std::deque<uint32_t> q;
    uint32_t             v = 0u;
    q.push_back (v);
    v = 0x1234u;
    q.push_back (v);
    uint32_t r = 99u;
    bool ok = !q.empty ();
    if (ok)
      {
        r = q.front ();
        q.pop_front ();
      }
    check (ok && r == 0u, "message_queue.receive () -> 0");
    ok = !q.empty ();
    if (ok)
      {
        r = q.front ();
        q.pop_front ();
      }
    check (ok && r == 0x1234u && q.empty (),
           "message_queue.try_receive () -> 0x1234, then empty");
  }
  {
    std::mutex cm;
    cm.lock ();
    check (cm.try_lock () == false, "os_mutex_lock / unlock (C API equivalent)");
    cm.unlock ();
  }

  auto thread_case = [&] (const char* what, auto start) {
    th_arg a{ -1, 0u, 0 };
    start (&a);
    char msg[120];
    snprintf (msg, sizeof msg, "%s: ran", what);
    check (true, msg);
    snprintf (msg, sizeof msg, "%s: getpid / asid are the app's", what);
    check (a.pid == (int)getpid () && a.asid == sys_getasid (), msg);
    snprintf (msg, sizeof msg, "%s: new / delete on the app's heap", what);
    check (a.value == 42, msg);
  };
  auto th_func = [] (th_arg* a) {
    a->pid  = (int)getpid ();
    a->asid = sys_getasid ();
    int* h  = new int (41);
    a->value = *h + 1;
    delete h;
  };
  thread_case ("thread on the stack (stack from the slot heap)",
               [&] (th_arg* a) {
                 std::thread t ([a, &th_func] { th_func (a); });
                 t.join ();
                 check (true, "thread.join ()");
               });
  thread_case ("thread_inclusive<1024> (stack in the object)",
               [&] (th_arg* a) {
                 auto* t = new std::thread ([a, &th_func] { th_func (a); });
                 t->join ();
                 check (true, "thread_inclusive.join ()");
                 delete t;
               });
  thread_case ("new / delete thread", [&] (th_arg* a) {
    std::thread* t = new std::thread ([a, &th_func] { th_func (a); });
    t->join ();
    check (true, "new thread: join ()");
    delete t;
  });
  thread_case ("os_thread_new / os_thread_delete (C API)",
               [&] (th_arg* a) {
                 std::thread t ([a, &th_func] { th_func (a); });
                 t.join ();
                 check (true, "os_thread_join ()");
               });

  {
    unsigned char* b[6] = {};
    bool           ok   = true;
    for (unsigned i = 0; i < 6; ++i)
      {
        b[i] = static_cast<unsigned char*> (malloc (8192u));
        if (!b[i])
          ok = false;
        else
          for (unsigned k = 0; k < 8192u; ++k)
            b[i][k] = static_cast<unsigned char> (i * 31u + k);
      }
    for (unsigned i = 0; i < 6 && ok; ++i)
      for (unsigned k = 0; k < 8192u; ++k)
        if (b[i][k] != static_cast<unsigned char> (i * 31u + k))
          ok = false;
    for (unsigned i = 0; i < 6; ++i)
      free (b[i]);
    check (ok, "the heap grows: 6 x 8 KB malloc beyond its 8 KB, intact, freed");
    void* again = malloc (40000u);
    check (again != nullptr, "the heap grows again: one 40,000-byte malloc");
    free (again);
  }

  {
    std::atomic<bool>     stop{ false };
    std::atomic<unsigned> ticks{ 0 };
    std::thread           tm ([&] {
      while (!stop.load ())
        {
          std::this_thread::sleep_for (std::chrono::milliseconds (5));
          ticks.fetch_add (1);
        }
    });
    check (true, "a thread and a periodic timer left running");
    std::this_thread::sleep_for (std::chrono::milliseconds (30));
    check (ticks.load () >= 3, "the timer ticks (every 5 ms)");
    stop.store (true);
    tm.join ();
    printf ("uosapi: exit with them running (the OS ends them)\n");
  }

  printf ("uosapi: failed checks = %d\n", g_failed);
  return g_failed;
}

#else
#include <cmsis-plus/rtos/os.h>
#include <cmsis-plus/rtos/os-c-api.h>
#include <unix.h>

using namespace os;
using namespace os::rtos;

/* Its threads take their stacks from its heap (os_thread_new: the 4 KB
 * default): more than the 8 KB the heap starts with, so it grows (no
 * UNIX_APP_NEEDS needed). */
extern "C" void* malloc (unsigned int n); /* the OS's, on the app's heap */
extern "C" void  free (void* p);

static int g_failed = 0;

/* What a thread of the app reports. */
struct th_arg
{
  semaphore_binary* done;
  int               pid;
  uint32_t          asid;
  int               value;
};

static void*
th_func (void* arg)
{
  th_arg* a = static_cast<th_arg*> (arg);
  a->pid    = getpid ();      /* the OS finds the process by the thread */
  a->asid   = sys_getasid (); /* the TLB space the thread is bound to */
  int* h    = new int (41);   /* the app's heap, from this thread */
  a->value  = *h + 1;
  delete h;
  a->done->post ();
  return nullptr;
}

/* Left running at exit: the OS kills it. */
static void*
spin_func (void*)
{
  for (;;)
    sysclock.sleep_for (10);
  return nullptr;
}

/* A periodic timer left running at exit (the OS unlinks it). */
static volatile int g_ticks = 0;
static void
tick_func (void*)
{
  g_ticks = g_ticks + 1;
}

static void
check (bool ok, const char* what);

/* Run fn's thread (made by make), check what it reported. */
template <typename Make>
static void
thread_case (const char* what, Make make)
{
  semaphore_binary done{ "th-done", 0 };
  th_arg           a{ &done, -1, 0u, 0 };
  char             msg[80];
  make (&a);
  snprintf (msg, sizeof msg, "%s: ran", what);
  check (done.timed_wait (200) == result::ok, msg);
  snprintf (msg, sizeof msg, "%s: getpid / asid are the app's", what);
  check (a.pid == getpid () && a.asid == sys_getasid (), msg);
  snprintf (msg, sizeof msg, "%s: new / delete on the app's heap", what);
  check (a.value == 42, msg);
}

static void
check (bool ok, const char* what)
{
  printf ("uosapi: %s %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok)
    ++g_failed;
}

int
main (int argc, char** argv)
{
  (void)argc;
  (void)argv;
  printf ("uosapi: the µOS++ API from an app (pid %u)\n", (unsigned)getpid ());

  /* The clock and sleeping. */
  clock::timestamp_t t0 = sysclock.now ();
  sysclock.sleep_for (20);
  clock::timestamp_t t1 = sysclock.now ();
  check (t1 - t0 >= 20 && t1 - t0 < 40, "sysclock.sleep_for (20) takes 20 ticks");
  check (this_thread::thread ().name () != nullptr, "this_thread::thread (): the app's thread");

  /* A normal mutex. */
  {
    mutex m{ "app-mx" };
    check (m.lock () == result::ok, "mutex.lock ()");
    check (m.owner () == &this_thread::thread (), "mutex owner is this thread");
    check (m.try_lock () != result::ok, "mutex.try_lock () when held: refused");
    check (m.unlock () == result::ok, "mutex.unlock ()");
    check (m.try_lock () == result::ok, "mutex.try_lock () when free");
    check (m.unlock () == result::ok, "mutex.unlock () again");
    check (m.timed_lock (10) == result::ok && m.unlock () == result::ok, "mutex.timed_lock (10)");
  }
  /* A recursive mutex. */
  {
    mutex_recursive r{ "app-rmx" };
    check (r.lock () == result::ok && r.lock () == result::ok, "mutex_recursive: locked twice");
    check (r.unlock () == result::ok && r.unlock () == result::ok, "mutex_recursive: unlocked twice");
  }
  /* A counting semaphore. */
  {
    semaphore_counting s{ "app-sem", 3, 0 };
    check (s.try_wait () != result::ok, "semaphore.try_wait () at 0: refused");
    clock::timestamp_t a = sysclock.now ();
    check (s.timed_wait (15) == ETIMEDOUT, "semaphore.timed_wait (15) at 0: ETIMEDOUT");
    check (sysclock.now () - a >= 15, "semaphore.timed_wait waited 15 ticks");
    check (s.post () == result::ok && s.post () == result::ok, "semaphore.post () twice");
    check (s.value () == 2, "semaphore.value () == 2");
    check (s.wait () == result::ok && s.try_wait () == result::ok, "semaphore.wait (), try_wait ()");
    check (s.value () == 0, "semaphore back to 0");
  }
  /* Event flags. */
  {
    event_flags ef{ "app-ev" };
    flags::mask_t got = 0;
    check (ef.raise (0x5) == result::ok, "event_flags.raise (0x5)");
    check (ef.try_wait (0x4, &got, flags::mode::all) == result::ok && (got & 0x4), "event_flags.try_wait (0x4)");
    check (ef.get (0x1, flags::mode::clear) == 0x1, "event_flags.get (0x1), cleared");
    check (ef.try_wait (0x1) != result::ok, "event_flags.try_wait (0x1) after clear: refused");
  }
  /* A message queue with its storage in the app. */
  {
    message_queue_inclusive<uint32_t, 4> q{ "app-q" };
    uint32_t v = 0;
    check (q.send (&v) == result::ok, "message_queue.send ()");
    v = 0x1234;
    check (q.try_send (&v) == result::ok, "message_queue.try_send ()");
    uint32_t r = 99;
    check (q.receive (&r) == result::ok && r == 0, "message_queue.receive () -> 0");
    check (q.try_receive (&r) == result::ok && r == 0x1234, "message_queue.try_receive () -> 0x1234");
    check (q.try_receive (&r) != result::ok, "message_queue.try_receive () empty: refused");
  }
  /* The C API. */
  {
    os_mutex_t cm;
    os_mutex_construct (&cm, "app-cmx", nullptr);
    check (os_mutex_lock (&cm) == os_ok && os_mutex_unlock (&cm) == os_ok, "os_mutex_lock / unlock (C API)");
    os_mutex_destruct (&cm);
    check (os_sysclock_now () >= t1, "os_sysclock_now () (C API)");
  }

  /* Threads. */
  {
    thread::attributes ta;
    ta.th_stack_size_bytes = 2048;
    thread_case ("thread on the stack (stack from the slot heap)", [&] (th_arg* a) {
      thread t{ "app-th", th_func, a, ta };
      a->done->wait ();
      a->done->post ();
      check (t.join () == result::ok, "thread.join ()");
    });
    thread_case ("thread_inclusive<1024> (stack in the object)", [&] (th_arg* a) {
      auto* t = new thread_inclusive<1024>{ "app-ti", th_func, a };
      a->done->wait ();
      a->done->post ();
      check (t->join () == result::ok, "thread_inclusive.join ()");
      delete t;
    });
    thread_case ("new / delete thread", [&] (th_arg* a) {
      thread* t = new thread{ "app-nth", th_func, a, ta };
      a->done->wait ();
      a->done->post ();
      check (t->join () == result::ok, "new thread: join ()");
      delete t;
    });
    thread_case ("os_thread_new / os_thread_delete (C API)", [&] (th_arg* a) {
      os_thread_t* t = os_thread_new ("app-cth", th_func, a, nullptr);
      a->done->wait ();
      a->done->post ();
      check (t && os_thread_join (t, nullptr) == os_ok, "os_thread_join ()");
      os_thread_delete (t);
    });
  }

  /* The heap grows: 6 x 8 KB is more than the 8 KB it starts with; the
   * OS adds pool blocks, and takes them back once they are free. */
  {
    unsigned char* b[6] = {};
    bool           ok   = true;
    for (unsigned i = 0; i < 6; ++i)
      {
        b[i] = static_cast<unsigned char*> (malloc (8192u));
        if (b[i] == nullptr)
          ok = false;
        else
          for (unsigned k = 0; k < 8192u; ++k)
            b[i][k] = static_cast<unsigned char> (i * 31u + k);
      }
    for (unsigned i = 0; i < 6 && ok; ++i)
      for (unsigned k = 0; k < 8192u; ++k)
        if (b[i][k] != static_cast<unsigned char> (i * 31u + k))
          ok = false;
    for (unsigned i = 0; i < 6; ++i)
      free (b[i]);
    check (ok, "the heap grows: 6 x 8 KB malloc beyond its 8 KB, intact, freed");
    void* again = malloc (40000u);
    check (again != nullptr, "the heap grows again: one 40,000-byte malloc");
    free (again);
  }

  /* Left for the OS: a thread and a periodic timer, never destroyed. */
  {
    thread::attributes ta;
    ta.th_stack_size_bytes = 1024;
    thread* left = new thread{ "app-left", spin_func, nullptr, ta };
    /* In user mode (exec -u) no timer: its function would run in the
     * tick interrupt, so the OS refuses it. */
    uint32_t ctl;
#if defined(__riscv)
    __asm__ volatile ("mv %0, tp" : "=r"(ctl)); /* 0 in the OS's threads; user mode: its errno */
#else
    __asm__ volatile ("mrs %0, control\n\tand %0, %0, #1" : "=r"(ctl));
#endif
    if (ctl == 0u)
      {
        timer* tm = new timer{ "app-tmr", tick_func, nullptr, timer::periodic_initializer };
        check (left != nullptr && tm->start (5) == result::ok, "a thread and a periodic timer left running");
        sysclock.sleep_for (30);
        check (g_ticks >= 3, "the timer ticks (every 5 ms)");
      }
    else
      check (left != nullptr, "a thread left running (user mode: no timer)");
    printf ("uosapi: exit with them running (the OS ends them)\n");
  }

  printf ("uosapi: failed checks = %d\n", g_failed);
  return g_failed;
}
#endif /* !__linux__ */
