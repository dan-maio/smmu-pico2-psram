/*
 * smp_mat_cpp.cpp - C++ 1000x1000 two-thread block linear solver.
 *
 * Linux:
 *     g++ -O2 -std=c++20 -pthread smp_mat_cpp.cpp -o smp_mat_cpp
 *     ./smp_mat_cpp
 *
 * UnixLite (RP2350):
 *     built as smp_mat_cpp_arm.elf / smp_mat_cpp_rv.elf.
 *
 * Same algorithm and paged layout as smp_mat_clean.c: N = 1000, B = 40,
 * 50 x 50 tiles of 20 x 20 floats, 10 MB in anonymous mmap memory.  On
 * UnixLite the mapping is VRAM (paged through SD swap); on Linux it is
 * ordinary memory.  Only the platform layer at the top differs.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __linux__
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

#include "mat_common.h"

#ifndef __linux__
UNIX_APP_NEEDS (.stack = 8192, .heap = 512, .thread_stack = 8192);
#endif

namespace
{
  constexpr int N         = 1000;
  constexpr int B         = 40;
  constexpr int T         = 20;
  constexpr int BT        = B / T;   /* 2 tiles per block side */
  constexpr int NB        = N / B;   /* 25 blocks */
  constexpr int NT        = N / T;   /* 50 tiles per row */
  constexpr int PAGE_BYTES = 4096;
  constexpr int TILE_PAGES = NT * NT;

  using Tile = float[T][T];

  using ThreadFn = int (*) (void*);

#ifdef __linux__
  constexpr int kMapFlags = MAP_PRIVATE | MAP_ANONYMOUS;

  inline void
  page_read (const void* va, void* dst, size_t len)
  {
    std::memcpy (dst, va, len);
  }

  inline void
  page_write (void* va, const void* src, size_t len)
  {
    std::memcpy (va, src, len);
  }

  inline bool
  platform_should_stop (void)
  {
    return false;
  }

  inline uint32_t
  platform_now_ticks (void)
  {
    using namespace std::chrono;
    const auto us = duration_cast<microseconds> (
        steady_clock::now ().time_since_epoch ())
                        .count ();
    return static_cast<uint32_t> (us);
  }

  inline int
  platform_cpu (void)
  {
    return sched_getcpu ();
  }

  class Worker
  {
  public:
    ~Worker ()
    {
      if (thread_.joinable ())
        thread_.join ();
    }

    bool
    start (ThreadFn fn, void* arg)
    {
      fn_  = fn;
      arg_ = arg;
      thread_ = std::thread ([this] { (void)fn_ (arg_); });
      return thread_.joinable ();
    }

    int
    join ()
    {
      if (thread_.joinable ())
        thread_.join ();
      return 0;
    }

  private:
    std::thread thread_;
    ThreadFn    fn_  = nullptr;
    void*       arg_ = nullptr;
  };

  class Barrier
  {
  public:
    bool
    init (volatile uint32_t*)
    {
      return true;
    }

    void
    wait ()
    {
      std::unique_lock<std::mutex> lock (mutex_);
      const unsigned              gen = gen_;
      if (++count_ == 2u)
        {
          count_ = 0u;
          ++gen_;
          cond_.notify_all ();
        }
      else
        {
          cond_.wait (lock, [this, gen] { return gen_ != gen; });
        }
    }

    void
    finish ()
    {
    }

  private:
    std::mutex              mutex_;
    std::condition_variable cond_;
    unsigned                count_ = 0u;
    unsigned                gen_   = 0u;
  };

#else /* UnixLite */

  constexpr int kMapFlags = MAP_ANONYMOUS;

  inline void
  page_read (const void* va, void* dst, size_t len)
  {
    (void)sys_vread (va, dst, static_cast<uint32_t> (len));
  }

  inline void
  page_write (void* va, const void* src, size_t len)
  {
    (void)sys_vwrite (va, src, static_cast<uint32_t> (len));
  }

  inline bool
  platform_should_stop (void)
  {
    return sys_should_stop () != 0;
  }

  inline uint32_t
  platform_now_ticks (void)
  {
    return sys_cycles ();
  }

  inline int
  platform_cpu (void)
  {
    return sched_getcpu ();
  }

  class Worker
  {
  public:
    bool
    start (ThreadFn fn, void* arg)
    {
      tid_ = sys_thread_create (fn, arg);
      return tid_ >= 0;
    }

    int
    join ()
    {
      return tid_ >= 0 ? sys_thread_join (tid_) : 0;
    }

  private:
    int tid_ = -1;
  };

  class Barrier
  {
  public:
    bool
    init (volatile uint32_t* words)
    {
      words_    = words;
      words_[0] = 0u;
      words_[1] = 0u;
      words_[2] = 0u;
      __atomic_thread_fence (__ATOMIC_SEQ_CST);
      return true;
    }

    void
    wait ()
    {
      __atomic_thread_fence (__ATOMIC_SEQ_CST);
      const uint32_t gen = sys_atomic_add (&words_[1], 0u);
      const uint32_t old = sys_atomic_add (&words_[0], 1u);
      if (old == 1u)
        {
          (void)sys_atomic_add (&words_[0], static_cast<uint32_t> (-2));
          (void)sys_atomic_add (&words_[1], 1u);
        }
      else
        {
          unsigned spins = 0u;
          while (sys_atomic_add (&words_[1], 0u) == gen)
            {
              if (++spins < 64u)
                sched_yield ();
              else
                usleep (1000u);
            }
        }
      __atomic_thread_fence (__ATOMIC_SEQ_CST);
    }

    void
    finish ()
    {
    }

    bool
    stop_requested (void) const
    {
      return sys_atomic_add (&words_[2], 0u) != 0u;
    }

    void
    request_stop (void)
    {
      (void)sys_atomic_add (&words_[2], 1u);
    }

  private:
    volatile uint32_t* words_ = nullptr;
  };

#endif

  class Solver
  {
  public:
    bool
    init (void)
    {
      base_ = static_cast<uint8_t*> (
          mmap (nullptr, map_bytes (), PROT_READ | PROT_WRITE, kMapFlags, -1, 0));
      if (base_ == MAP_FAILED)
        return false;
#ifndef __linux__
      bar_ = reinterpret_cast<volatile uint32_t*> (bar_page ());
#endif
      return barrier_.init (reinterpret_cast<volatile uint32_t*> (bar_page ()));
    }

    void
    shutdown (void)
    {
      barrier_.finish ();
      if (base_ != nullptr)
        {
          (void)munmap (base_, map_bytes ());
          base_ = nullptr;
        }
    }

    void
    build (void)
    {
      Tile C;
      for (int br = 0; br < NT; ++br)
        {
          float rsum[T];
          float bi[T];
          for (int r = 0; r < T; ++r)
            {
              rsum[r] = 0.0f;
              bi[r]   = 0.0f;
            }
          for (int bc = 0; bc < NT; ++bc)
            {
              if (bc == br)
                continue;
              for (int r = 0; r < T; ++r)
                for (int c = 0; c < T; ++c)
                  {
                    const float v = mat_offdiag (
                        static_cast<uint32_t> (br * T + r),
                        static_cast<uint32_t> (bc * T + c));
                    C[r][c] = v;
                    rsum[r] = rsum[r] + mat_fabs (v);
                    bi[r]   = bi[r]
                            + v * mat_xtrue (static_cast<uint32_t> (bc * T + c));
                  }
              page_write (tile_va (br, bc), C, sizeof (C));
            }
          for (int r = 0; r < T; ++r)
            {
              for (int c = 0; c < T; ++c)
                {
                  if (r == c)
                    continue;
                  const float v = mat_offdiag (
                      static_cast<uint32_t> (br * T + r),
                      static_cast<uint32_t> (br * T + c));
                  C[r][c] = v;
                  rsum[r] = rsum[r] + mat_fabs (v);
                  bi[r]   = bi[r]
                          + v * mat_xtrue (static_cast<uint32_t> (br * T + c));
                }
              const float d = rsum[r] + 5.0f;
              C[r][r]      = d;
              bi[r]        = bi[r]
                      + d * mat_xtrue (static_cast<uint32_t> (br * T + r));
            }
          page_write (tile_va (br, br), C, sizeof (C));
          page_write (b_page () + static_cast<size_t> (br) * T * sizeof (float), bi,
                      sizeof (bi));
          if ((br % 10) == 9)
            printf ("[SMP-MAT] build rows %d / %d\n", (br + 1) * T, N);
        }
    }

    void
    run (int id, bool single)
    {
      if (id == 0)
        cpu_main = platform_cpu ();
      else
        cpu_worker = platform_cpu ();

      bool stop = false;
      for (int k = 0; k < NB - 1; ++k)
        {
          if (id == 0)
            {
              load_diagonal_transposed (k);
              decompose ();
            }
          if (platform_should_stop ())
            request_stop ();
          if (!single)
            {
              barrier_.wait ();
              if (stop_requested ())
                {
                  stop = true;
                  break;
                }
            }
          else if (stop_requested ())
            {
              stop = true;
              break;
            }

          for (int i = k + 1; i < NB; ++i)
            if (single || (((i - (k + 1)) & 1) == id))
              {
                bool work_stop = false;
                process_row_block (k, i, &work_stop);
                if (single && id == 0 && !work_stop)
                  printf ("[SMP-MAT] eliminate block %d / %d row %d / %d\n",
                          k + 1, NB - 1, i - k, NB - 1 - k);
                if (work_stop)
                  {
                    stop = true;
                    break;
                  }
              }

          if (platform_should_stop ())
            request_stop ();
          if (!single)
            barrier_.wait ();
          if (stop_requested ())
            {
              stop = true;
              break;
            }
          if (id == 0)
            printf ("[SMP-MAT] eliminate block %d / %d\n", k + 1, NB - 1);
        }

      if (id == 0 && !stop)
        back_substitute ();
    }

    static int
    worker_entry (void* arg)
    {
      static_cast<Solver*> (arg)->run (1, false);
      return 0;
    }

    bool
    check_result (float* x0, float* maxe)
    {
      float m = 0.0f;
      float first = 0.0f;
      bool  ok = true;
      float xb[B];
      for (int b = 0; b < NB; ++b)
        {
          page_read (x_page () + static_cast<size_t> (b) * B * sizeof (float), xb,
                     sizeof (xb));
          if (b == 0)
            first = xb[0];
          for (int r = 0; r < B; ++r)
            {
              const float e = mat_fabs (
                  xb[r] - mat_xtrue (static_cast<uint32_t> (b * B + r)));
              m = e > m ? e : m;
              if (!(xb[r] == xb[r]))
                ok = false;
            }
        }
      *x0   = first;
      *maxe = m;
      return ok && (m < 1e-3f);
    }

    bool
    stop_requested (void) const
    {
#ifdef __linux__
      return false;
#else
      return barrier_.stop_requested ();
#endif
    }

    void
    request_stop (void)
    {
#ifndef __linux__
      barrier_.request_stop ();
#endif
    }

    int cpu_main   = -1;
    int cpu_worker = -1;

  private:
    uint8_t* map_ptr (size_t page) const
    {
      return base_ + page * static_cast<size_t> (PAGE_BYTES);
    }

    uint8_t*
    tile_va (int tr, int tc)
    {
      return map_ptr (static_cast<size_t> (tr * NT + tc));
    }

    uint8_t*
    b_page (void)
    {
      return map_ptr (TILE_PAGES);
    }

    uint8_t*
    x_page (void)
    {
      return map_ptr (TILE_PAGES + 1);
    }

    uint8_t*
    bar_page (void)
    {
      return map_ptr (TILE_PAGES + 2);
    }

    size_t
    map_bytes (void) const
    {
      return static_cast<size_t> (TILE_PAGES + 3) * PAGE_BYTES;
    }

    void
    decompose (void)
    {
      for (int i = 0; i < B; ++i)
        pivot_[i] = i;
      for (int i = 0; i < B; ++i)
        {
          float max_val = 0.0f;
          int   max_row = i;
          for (int r = i; r < B; ++r)
            {
              const float v = mat_fabs (lu_[r][i]);
              if (v > max_val)
                {
                  max_val = v;
                  max_row = r;
                }
            }
          if (max_row != i)
            {
              const int tv   = pivot_[i];
              pivot_[i]      = pivot_[max_row];
              pivot_[max_row] = tv;
              for (int c = 0; c < B; ++c)
                {
                  const float f    = lu_[i][c];
                  lu_[i][c]        = lu_[max_row][c];
                  lu_[max_row][c]  = f;
                }
            }
          for (int r = i + 1; r < B; ++r)
            {
              const float factor = lu_[r][i] / lu_[i][i];
              lu_[r][i]          = factor;
              for (int c = i + 1; c < B; ++c)
                lu_[r][c] = lu_[r][c] - factor * lu_[i][c];
            }
        }
    }

    void
    solve_row (float x[B]) const
    {
      float t[B];
      for (int i = 0; i < B; ++i)
        {
          t[i] = x[pivot_[i]];
          for (int j = 0; j < i; ++j)
            t[i] = t[i] - lu_[i][j] * t[j];
        }
      for (int i = B - 1; i >= 0; --i)
        {
          float v = t[i];
          for (int j = i + 1; j < B; ++j)
            v = v - lu_[i][j] * x[j];
          x[i] = v / lu_[i][i];
        }
    }

    void
    load_diagonal_transposed (int k)
    {
      Tile C;
      for (int tr = 0; tr < BT; ++tr)
        for (int tc = 0; tc < BT; ++tc)
          {
            page_read (tile_va (k * BT + tr, k * BT + tc), C, sizeof (C));
            for (int r = 0; r < T; ++r)
              for (int c = 0; c < T; ++c)
                lu_[tc * T + c][tr * T + r] = C[r][c];
          }
    }

    void
    load_diagonal (int k)
    {
      Tile C;
      for (int tr = 0; tr < BT; ++tr)
        for (int tc = 0; tc < BT; ++tc)
          {
            page_read (tile_va (k * BT + tr, k * BT + tc), C, sizeof (C));
            for (int r = 0; r < T; ++r)
              for (int c = 0; c < T; ++c)
                lu_[tr * T + r][tc * T + c] = C[r][c];
          }
    }

    void
    process_row_block (int k, int i, bool* stop)
    {
      Tile  C, M, K;
      float bk[B];
      float bi[B];
      float row[B];

      page_read (b_page () + static_cast<size_t> (k) * B * sizeof (float), bk,
                 sizeof (bk));
      page_read (b_page () + static_cast<size_t> (i) * B * sizeof (float), bi,
                 sizeof (bi));

      for (int r = 0; r < B; ++r)
        {
          const int gr = i * BT + r / T;
          const int lr = r % T;
          for (int tc = 0; tc < BT; ++tc)
            page_read (tile_va (gr, k * BT + tc)
                           + static_cast<size_t> (lr) * T * sizeof (float),
                       &row[tc * T], T * sizeof (float));
          solve_row (row);
          float s = 0.0f;
          for (int c = 0; c < B; ++c)
            s = s + row[c] * bk[c];
          bi[r] = bi[r] - s;
          for (int tc = 0; tc < BT; ++tc)
            page_write (tile_va (gr, k * BT + tc)
                            + static_cast<size_t> (lr) * T * sizeof (float),
                        &row[tc * T], T * sizeof (float));
          if ((r & 7) == 7 && platform_should_stop ())
            {
              request_stop ();
              *stop = true;
              break;
            }
        }
      page_write (b_page () + static_cast<size_t> (i) * B * sizeof (float), bi,
                  sizeof (bi));

      for (int j = k + 1; j < NB && !*stop; ++j)
        {
          for (int tr = 0; tr < BT && !*stop; ++tr)
            for (int tc = 0; tc < BT; ++tc)
              {
                page_read (tile_va (i * BT + tr, j * BT + tc), C, sizeof (C));
                for (int kt = 0; kt < BT; ++kt)
                  {
                    page_read (tile_va (i * BT + tr, k * BT + kt), M, sizeof (M));
                    page_read (tile_va (k * BT + kt, j * BT + tc), K, sizeof (K));
                    for (int rr = 0; rr < T; ++rr)
                      for (int cc = 0; cc < T; ++cc)
                        {
                          float sum = 0.0f;
                          for (int kk = 0; kk < T; ++kk)
                            sum = sum + M[rr][kk] * K[kk][cc];
                          C[rr][cc] = C[rr][cc] - sum;
                        }
                  }
                page_write (tile_va (i * BT + tr, j * BT + tc), C, sizeof (C));
                if (platform_should_stop ())
                  {
                    request_stop ();
                    *stop = true;
                    break;
                  }
              }
        }
    }

    void
    back_substitute (void)
    {
      Tile  C;
      float rhs[B];
      float xj[B];

      for (int ib = NB - 1; ib >= 0; --ib)
        {
          if (platform_should_stop ())
            {
              request_stop ();
              return;
            }
          page_read (b_page () + static_cast<size_t> (ib) * B * sizeof (float), rhs,
                     sizeof (rhs));
          for (int jb = ib + 1; jb < NB; ++jb)
            {
              page_read (x_page () + static_cast<size_t> (jb) * B * sizeof (float),
                         xj, sizeof (xj));
              for (int tr = 0; tr < BT; ++tr)
                for (int tc = 0; tc < BT; ++tc)
                  {
                    page_read (tile_va (ib * BT + tr, jb * BT + tc), C, sizeof (C));
                    for (int r = 0; r < T; ++r)
                      {
                        float s = 0.0f;
                        for (int c = 0; c < T; ++c)
                          s = s + C[r][c] * xj[tc * T + c];
                        rhs[tr * T + r] = rhs[tr * T + r] - s;
                      }
                  }
            }
          load_diagonal (ib);
          decompose ();
          solve_row (rhs);
          page_write (x_page () + static_cast<size_t> (ib) * B * sizeof (float), rhs,
                      sizeof (rhs));
        }
    }

    uint8_t*  base_ = nullptr;
#if !defined(__linux__)
    volatile uint32_t* bar_ = nullptr;
#endif
    Barrier barrier_;
    float   lu_[B][B];
    int     pivot_[B];
  };
} /* namespace */

static Solver solver;

int
main (int argc, char** argv)
{
  if (!solver.init ())
    {
      printf ("[SMP-MAT] mmap/barrier init failed\n");
      return 1;
    }

  printf ("[SMP-MAT] 1000x1000 block solver (C++): N=%d B=%d blocks=%d\n",
               N, B, NB);
  solver.build ();
  if (platform_should_stop ())
    {
      solver.shutdown ();
      return 3;
    }

  const uint32_t t0 = platform_now_ticks ();
  Worker         worker;
  const bool     two = worker.start (&Solver::worker_entry, &solver);
  if (two)
    {
      printf ("[SMP-MAT] two threads (main + worker)\n");
      solver.run (0, false);
      const int wrc = worker.join ();
      if (wrc != 0)
        {
          printf ("[SMP-MAT] worker returned %d\n", wrc);
          solver.shutdown ();
          return 1;
        }
    }
  else
    {
      printf ("[SMP-MAT] no worker thread: single-thread mode\n");
      solver.run (0, true);
    }
  const uint32_t elapsed = platform_now_ticks () - t0;
  if (solver.stop_requested () || platform_should_stop ())
    {
      printf ("[SMP-MAT] stopped\n");
      solver.shutdown ();
      return 3;
    }

  float x0   = 0.0f;
  float maxe = 0.0f;
  const bool ok = solver.check_result (&x0, &maxe);

  if (solver.cpu_worker >= 0)
    printf ("[SMP-MAT] cpus: main=%d worker=%d elapsed ticks=%lu\n",
                 solver.cpu_main, solver.cpu_worker,
                 static_cast<unsigned long> (elapsed));
  else
    printf ("[SMP-MAT] cpus: main=%d single-thread elapsed ticks=%lu\n",
                 solver.cpu_main, static_cast<unsigned long> (elapsed));

  printf ("[SMP-MAT] done: x[0]=%.6f max|x-x_true|=%.6f  %s\n",
               static_cast<double> (x0), static_cast<double> (maxe),
               ok ? "PASS" : "FAIL");
  printf ("%s: %d check(s) failed\n",
               (argc > 0 && argv && argv[0]) ? argv[0] : "smp_mat_cpp",
               ok ? 0 : 1);

  solver.shutdown ();
  return ok ? 0 : 2;
}
