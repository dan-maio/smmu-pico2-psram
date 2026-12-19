# Portable Linux/UnixMixt shim reference (dyn tree)

Use the shared host shim in `tests/rp2350-unix-mixt/host/unix_host.h` on
Linux; do not copy a private POSIX shim into each app. On the board include
libunix `unix.h`. Keep one source compiling both ways and use the same
algorithm/check markers.

## C skeleton

```c
#define _GNU_SOURCE
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __linux__
#include "../host/unix_host.h"   /* adjust relative path */
#else
#include "unix.h"                /* UnixLite libunix only */
#endif

#include "my_common.h"

#ifndef __linux__
UNIX_APP_NEEDS (.stack = 8192, .heap = 512, .thread_stack = 8192);
#endif
```

Shared header (`mat_common.h` pattern):

```c
#ifndef MY_COMMON_H
#define MY_COMMON_H
#ifndef __linux__
#include "../../rp2350-unix-lite/unix_abi.h"
#else
#include <stdint.h>
#endif
/* pure helpers using uint32_t/float, no OS calls */
#endif
```

C++ skeleton (`smp_mat_cpp.cpp` / `shm_cpp` pattern):

```cpp
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __linux__
#include "../host/unix_host.h"
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sched.h>
#include <sys/mman.h>
#include <thread>
using std::printf;
#else
#include "unix.h"
#endif

#include "my_common.h"

#ifndef __linux__
UNIX_APP_NEEDS (.stack = 8192, .heap = 512, .thread_stack = 8192);
#endif
```

C++ notes:
- `_GNU_SOURCE` may be predefined by host compiler; guard with `#ifndef`.
- Keep `std::thread`, `<mutex>`, `<chrono>`, `std::printf` only in the
  `__linux__` branch; board branch uses libunix `printf` and
  `sys_thread_create/join`, `sys_cycles`, `sys_should_stop`,
  `sched_getcpu`.
- Static file-scope objects work on board: OS/supervisor runs constructors
  (`.init_array`) and C++ runtime; exceptions/RTTI need EH build rules.
- Host shim maps threads to pthreads, SHM to `/dev/shm/unixmixt_*`, files
  to cwd files, `SIGINT/SIGTERM` to stop, `sys_vread/vwrite` to memcpy,
  `sys_flash_map/mmap/mmap_rw` to reading cwd files for `fmap`.
- Host maps `MAP_FIXED` to hint and `sys_getasid()`→1; never depend on
  fixed virtual addresses in portable app logic (use returned pointer).
- Host `sys_getc_nonblock`/`getchar` uses raw-ish stdin; `host_stdin_raw`
  in `unix_host.h` switches a tty to non-canonical for single-key `'x'`
  tests and restores on exit; in pipes canonical issue does not apply.
  For pty/manual tests send a newline or use the host test harness.

## Platform primitives to abstract

| Concern | Linux (via `unix_host.h` + std) | UnixLite board |
|---|---|---|
| thread create/join | pthread/`std::thread` | `sys_thread_create(fn,arg)` / `sys_thread_join(tid)`; check `tid < 0` for guest fallback |
| barrier | `pthread_barrier_t` or mutex+condvar | VRAM words + `sys_atomic_add`; reset count/gen |
| stop | `sys_should_stop()` (shim SIGINT/SIGTERM) or `false` | `sys_should_stop()`; poll in long loops |
| timing | `clock_gettime(CLOCK_MONOTONIC)` / `std::chrono` | `sys_cycles()` |
| CPU id | `sched_getcpu()` | `sched_getcpu()` returns 0/1 (guest reports 1) |
| VRAM read/write | `memcpy` | `sys_vread(va,dst,len)` / `sys_vwrite(va,src,len)` per block |
| mmap flags | `MAP_PRIVATE|MAP_ANONYMOUS` (host shim fixes) | `MAP_ANONYMOUS` (PRIVATE/FIXED/GUARD also) |
| sleeps/yield | `usleep`/`sched_yield` | libunix `usleep` (1 ms ticks), `sched_yield` |
| output | `printf` | libunix `printf` |

## VRAM barrier pattern (Linux uses pthread/std; board uses VRAM)

Board C example (`smp_mat_cpp.cpp` / older portable apps):

```c
volatile uint32_t* g_bar; /* at end of a VRAM page: [0] count, [1] gen, [2] stop */
static void barrier_wait (void)
{
  uint32_t gen = sys_atomic_add (&g_bar[1], 0u);
  uint32_t old = sys_atomic_add (&g_bar[0], 1u);
  if (old == 1u)
    {
      (void)sys_atomic_add (&g_bar[0], (uint32_t)-2);
      (void)sys_atomic_add (&g_bar[1], 1u);
    }
  else
    {
      unsigned spins = 0u;
      while (sys_atomic_add (&g_bar[1], 0u) == gen)
        {
          if (++spins < 64u)
            sched_yield ();
          else
            usleep (1000u);
        }
    }
}
```

On Linux use `pthread_barrier_wait` / `std::condition_variable` with same
platform function names. For cross-process tests use named SHM
(`sys_shm_open` at `0x6ff00000`), `sys_atomic_add`, and `sys_shm_unlink`.

## Guest fallback and progress

```c
struct thread_handle { int tid; };
static bool thread_start (struct thread_handle* h,
                          int (*fn) (void*), void* arg)
{
  h->tid = sys_thread_create (fn, arg);
  return h->tid >= 0;  /* false for guests (returns -1) */
}
...
bool two = thread_start (&worker, worker_main, NULL);
if (two) { printf ("two threads (main + worker)\n"); solver_run (0, false); ... }
else     { printf ("no worker thread: single-thread mode\n"); solver_run (0, true); }
```

- Guest tasks share Core 1 cooperatively with native apps; guest syscalls/
  VRAM traps are RPCs through Core 0. Keep progress lines visible in loops
  (e.g. `[SMP-MAT] eliminate block k / 24 row r / n`), sleep/yield
  periodically, and check `sys_should_stop()`.
- Guest heap can grow through Core 0 (`RV_RPC_HEAP_GROW`, up to 4 regions)
  but guest stack is fixed; keep deep locals modest.
- `shm_cpp` style key loop: `sys_getc_nonblock()` / host raw stdin returns
  `'x'` immediately when a tty; on board plain shell doesn't deliver app
  keys (use `--mux` focused pane), host uses pty/pipe; always check stop
  and short receive timeout (`exec ... 150` parameter in `shm_cpp_cons`)
  and print `[TAG]` markers expected by `test-shell.py`.

## Common portable pitfalls

- `UNIX_APP_NEEDS` must be under `#ifndef __linux__` (host header defines
  empty macro too, but guard for clarity).
- Do not include `"unix.h"` on Linux (it pulls `unix_abi.h` and target
  macros); use host header; do not include target-only headers or
  registers.
- Do not use `#ifdef __linux__` only around includes while target-only
  semantics leak into shared algorithm; isolate in small helpers with same
  names.
- Host test run dir is cleaned by `run_host_tests.py`; file APIs use cwd;
  create `FMAP.DAT` etc there if testing.
- Keep `-pthread` in host flags; C++ `-std=gnu++20`.
- Validate on host first:
  `gcc -O2 -std=gnu11 -Wall -Wextra -pthread ...`,
  `g++ -O2 -std=gnu++20 -Wall -Wextra -pthread ...`, then
  `make -C tests/rp2350-unix-mixt/host test`.
