/*
 * main.cpp - Dual-Core µOS++ IIIe SMP Blocked 1500 x 1500 double Linear Solver
 *            (A * x = b, 17.58 MiB matrix) using 1 GB microSD-backed smmu!
 *
 * Runs genuine µOS++ IIIe SMP threads on BOTH Cortex-M33 cores of the
 * Waveshare RP2350-PiZero:
 *   - Core 0 (solver_c0) & Core 1 (solver_c1) split the trailing row panels
 *     50/50 in parallel, synchronized by SIO hardware-spinlock barriers
 *     (slots 2 & 3; kernel = 0, UART = 1, smmu = 31).
 *   - Hot double-precision BLAS-3 kernels (mat_mul_sub, lu_decompose,
 *     lu_solve) live in .sram_text so both cores execute all 2.25 GFLOPs
 *     simultaneously at full SRAM speed with zero XIP Flash contention!
 *   - All matrix I/O flows through smmu (128 KB SRAM frames, 24 MB virtual
 *     window, 1 GB microSD swap on SPI1 @ 25 MHz), with SIO spinlock 31
 *     automatically serializing microSD page transfers between Core 0 & 1.
 */

#include <cmsis-plus/rtos/os.h>

#include <bsp/led.hpp>
#include <bsp/multicore.hpp>
#include <bsp/rp2350.hpp>
#include <bsp/uart.hpp>

#include "sdcard.h"
#include <smmu/smmu.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace os::rtos;

extern "C"
{
  void port_smp_secondary_start (void);
  unsigned port_core1_stack_top (void);
  unsigned port_cpu_id (void);
  void port_smp_core0_ipi_enable (void);

  void core_enable_dwt (void);
  bool platform_psram_ok (void);
  void aprintf (const char* fmt, ...);
  [[noreturn]] void app_exit (int code);
  uint32_t app_cycles (void);
  uint32_t app_cpu_hz (void);
  extern volatile bool g_core1_faulted;
  extern char g_core1_fault_buf[256];
}

namespace os
{
  namespace rtos
  {
    namespace scheduler
    {
      extern thread* os_idle_thread_core[OS_NCPU];
    }
  }
}

#ifndef MAT_N
#define MAT_N 1500
#endif
#ifndef MAT_B
#define MAT_B 50
#endif
#if (MAT_N % MAT_B) != 0
#error "MAT_N must be divisible by MAT_B"
#endif

#if defined(MAT_FLOAT)
using scalar_t = float;
#define SCALAR_NAME  "float (hw-FPU)"
#define SCALAR_ZERO  0.0f
#define SCALAR_ONE   1.0f
#define SCALAR_FIVE  5.0f
#define SCALAR_TEN   10.0f
#define PIVOT_EPS    1e-6f
#define PASS_TOL     1e-4
#define PERSIST_MAG  0x534D5046u /* "SMPF" */
#define PANEL_ROWS   4           /* 4 rows/core (40 KB/core) -> 4x fewer A_kj reads */
#else
using scalar_t = double;
#define SCALAR_NAME  "double (soft-FP)"
#define SCALAR_ZERO  0.0
#define SCALAR_ONE   1.0
#define SCALAR_FIVE  5.0
#define SCALAR_TEN   10.0
#define PIVOT_EPS    1e-14
#define PASS_TOL     1e-9
#define PERSIST_MAG  0x534D504Du /* "SMPM" */
#define PANEL_ROWS   2           /* 2 rows/core (40 KB/core) */
#endif

#define N          MAT_N
#define B          MAT_B
#define NUM_BLOCKS (N / B) /* 30 for N=1500, B=50 */

#define PAGE_SHIFT 12
#define PAGE_SIZE  (1u << PAGE_SHIFT)
#define BLOCK_BYTES  (B * B * (uint32_t)sizeof (scalar_t))
#define BLOCK_STRIDE (((BLOCK_BYTES + PAGE_SIZE - 1u) / PAGE_SIZE) * PAGE_SIZE)
#define MATRIX_BYTES ((uint32_t)NUM_BLOCKS * (uint32_t)NUM_BLOCKS * BLOCK_STRIDE)

#define WIN_BASE 0x60000000u
#define WIN_SIZE (24u << 20) /* 24 MB virtual window */

#ifndef FRAMES_KB
#define FRAMES_KB 128
#endif
#define NFRAMES ((FRAMES_KB * 1024u) >> PAGE_SHIFT)
#define NPAGES  (WIN_SIZE >> PAGE_SHIFT)

static_assert (MATRIX_BYTES <= WIN_SIZE, "Matrix exceeds 24 MB window");

/* ---- Wrap-safe 64-bit wall clock (Core 0 DWT CYCCNT) ---- */
static uint64_t g_cyc64 = 0;
static uint32_t g_cyc_last = 0;

static void
clock64_init (void)
{
  g_cyc_last = app_cycles ();
  g_cyc64 = 0;
}

/* Always call from Core 0 (os_main or solver_c0) so DWT is monotonic. */
static uint64_t
now_us64_core0 (void)
{
  uint32_t cur = app_cycles ();
  g_cyc64 += static_cast<uint32_t> (cur - g_cyc_last);
  g_cyc_last = cur;
  return (g_cyc64 * 1000000ull) / app_cpu_hz ();
}

/* ---- Fixed-point formatters (nano.specs omits %f / %e) ---- */
static void
fmt_sci (char* out, size_t n, double v)
{
  if (v == 0.0)
    {
      std::strncpy (out, "0.000e+00", n);
      out[n - 1] = '\0';
      return;
    }
  bool neg = v < 0.0;
  if (neg)
    v = -v;
  int exp10 = 0;
  while (v >= 10.0)
    {
      v *= 0.1;
      exp10++;
    }
  while (v < 1.0 && exp10 > -99)
    {
      v *= 10.0;
      exp10--;
    }
  uint32_t scaled = static_cast<uint32_t> (v * 1000.0 + 0.5);
  if (scaled >= 10000u)
    {
      scaled /= 10u;
      exp10++;
    }
  char sign = exp10 < 0 ? '-' : '+';
  int aexp = exp10 < 0 ? -exp10 : exp10;
  unsigned i = 0;
  if (neg && i + 1 < n)
    out[i++] = '-';
  if (i + 10 < n)
    {
      out[i++] = static_cast<char> ('0' + (scaled / 1000u) % 10u);
      out[i++] = '.';
      out[i++] = static_cast<char> ('0' + (scaled / 100u) % 10u);
      out[i++] = static_cast<char> ('0' + (scaled / 10u) % 10u);
      out[i++] = static_cast<char> ('0' + scaled % 10u);
      out[i++] = 'e';
      out[i++] = sign;
      out[i++] = static_cast<char> ('0' + (aexp / 10) % 10);
      out[i++] = static_cast<char> ('0' + aexp % 10);
    }
  out[i] = '\0';
}

static void
fmt_fixed4 (char* out, size_t n, double v)
{
  bool neg = v < 0.0;
  if (neg)
    v = -v;
  uint32_t ip = static_cast<uint32_t> (v);
  uint32_t fp = static_cast<uint32_t> ((v - static_cast<double> (ip)) * 10000.0
                                       + 0.5);
  if (fp >= 10000u)
    {
      ip++;
      fp -= 10000u;
    }
  unsigned i = 0;
  if (neg && i + 1 < n)
    out[i++] = '-';
  char tmp[12];
  unsigned t = 0;
  do
    {
      tmp[t++] = static_cast<char> ('0' + ip % 10u);
      ip /= 10u;
    }
  while (ip != 0u && t < sizeof tmp);
  while (t > 0 && i + 1 < n)
    out[i++] = tmp[--t];
  if (i + 5 < n)
    {
      out[i++] = '.';
      out[i++] = static_cast<char> ('0' + (fp / 1000u) % 10u);
      out[i++] = static_cast<char> ('0' + (fp / 100u) % 10u);
      out[i++] = static_cast<char> ('0' + (fp / 10u) % 10u);
      out[i++] = static_cast<char> ('0' + fp % 10u);
    }
  out[i] = '\0';
}

/* ---- Generation-based SIO hardware-spinlock Barrier (from smp-mat-test) */
class Barrier
{
public:
  void
  init (int count, uint32_t sio_slot)
  {
    target_count_ = count;
    current_count_ = 0;
    generation_ = 0;
    slot_ = sio_slot;
  }

  void
  wait (void)
  {
    __asm__ volatile ("dmb" ::: "memory");
    int gen = generation_;
    while (rp2350::reg (rp2350::SIO_SPINLOCK0 + 4u * slot_) == 0u)
      {
        this_thread::yield ();
      }
    current_count_ = current_count_ + 1;
    if (current_count_ == target_count_)
      {
        current_count_ = 0;
        generation_ = generation_ + 1;
        rp2350::reg (rp2350::SIO_SPINLOCK0 + 4u * slot_) = 1u;
      }
    else
      {
        rp2350::reg (rp2350::SIO_SPINLOCK0 + 4u * slot_) = 1u;
        while (generation_ == gen)
          {
            this_thread::yield ();
          }
      }
    __asm__ volatile ("dmb" ::: "memory");
  }

private:
  int target_count_ = 0;
  volatile int current_count_ = 0;
  volatile int generation_ = 0;
  uint32_t slot_ = 2;
};

/* ---- Static SRAM pools (~490 KB / 520 KB SRAM) ---- */
static uint8_t s_frames[NFRAMES * PAGE_SIZE] __attribute__ ((aligned (16)));
static smmu_frame_t s_fdesc[NFRAMES];
static smmu_pte_t s_global_pte[NPAGES];                   /* 48 KB */
static uint32_t s_swap_bitmap[SMMU_MAX_SWAP_SLOTS / 32u]; /* 32 KB = 1 GB */

/* Per-core SRAM workspaces. */
static scalar_t s_M_panel[OS_NCPU][PANEL_ROWS][B][B];
static scalar_t s_Akj[OS_NCPU][B][B];
static scalar_t s_Aij[OS_NCPU][B][B];
static scalar_t s_LU_k_T[B][B];
static int s_piv_k_T[B];

/* Vectors. */
static scalar_t s_b[N];
static scalar_t s_b_orig[N];
static scalar_t s_x[N];
static scalar_t s_x_true[N];

/* SMP synchronization & thread state. */
static Barrier g_barrier_lu;
static Barrier g_barrier_step;
static volatile bool g_solver_ok = true;
static volatile bool g_solver_done = false;
static volatile bool g_affinity_set = false;
static volatile uint32_t g_core_mm_count[OS_NCPU] = { 0, 0 };
static volatile uint32_t g_core_smp_check[OS_NCPU] = { 0, 0 };
static uint64_t g_solve_start_us = 0;
static uint64_t g_solve_end_us = 0;

static thread::stack::element_t s_idle1_stack[512];
static thread::stack::element_t s_solver_stacks[OS_NCPU][1024];
static thread* s_solver_threads[OS_NCPU];
static char s_solver_names[OS_NCPU][16];

/* ---- Deterministic off-diagonal generator ---- */
static inline scalar_t
offdiag_val (int r, int c)
{
  uint32_t h = (static_cast<uint32_t> (r) * 2654435761u)
               ^ (static_cast<uint32_t> (c) * 2246822519u) ^ 0x5A3C9E17u;
  h ^= h >> 16;
  h *= 0x7FEB352Du;
  h ^= h >> 15;
  h *= 0x846CA68Bu;
  h ^= h >> 16;
  return -SCALAR_FIVE
         + (static_cast<scalar_t> (h & 0xFFFFFFu)
            * (SCALAR_TEN / static_cast<scalar_t> (16777215.0)));
}

static inline uint32_t
block_va (int br, int bc)
{
  return WIN_BASE
         + (static_cast<uint32_t> (br) * static_cast<uint32_t> (NUM_BLOCKS)
            + static_cast<uint32_t> (bc))
               * BLOCK_STRIDE;
}

static void
get_block (int br, int bc, scalar_t dst[B][B])
{
  if (rp2350::cpu_id () == 0u)
    (void)now_us64_core0 ();
  int r = smmu_read (smmu_global_space (), block_va (br, bc), dst, BLOCK_BYTES);
  if (r != SMMU_OK)
    {
      aprintf ("\nERROR: smmu_read block (%d,%d) failed (%d) on core %u\n", br,
               bc, r, rp2350::cpu_id ());
      aprintf ("RESULT: FAIL\n");
      app_exit (1);
    }
}

static void
set_block (int br, int bc, const scalar_t src[B][B])
{
  if (rp2350::cpu_id () == 0u)
    (void)now_us64_core0 ();
  int r = smmu_write (smmu_global_space (), block_va (br, bc), src,
                      BLOCK_BYTES);
  if (r != SMMU_OK)
    {
      aprintf ("\nERROR: smmu_write block (%d,%d) failed (%d) on core %u\n",
               br, bc, r, rp2350::cpu_id ());
      aprintf ("RESULT: FAIL\n");
      app_exit (1);
    }
}

/* ---- Hot BLAS-3 kernels placed in SRAM (.sram_text) ---- */
__attribute__ ((section (".sram_text"), noinline)) static bool
lu_decompose (const scalar_t M[B][B], scalar_t LU[B][B], int pivot[B])
{
  std::memcpy (LU, M, BLOCK_BYTES);
  for (int i = 0; i < B; ++i)
    pivot[i] = i;

  for (int i = 0; i < B; ++i)
    {
      scalar_t max_val = SCALAR_ZERO;
      int max_row = i;
      for (int r = i; r < B; ++r)
        {
          scalar_t v = std::fabs (LU[r][i]);
          if (v > max_val)
            {
              max_val = v;
              max_row = r;
            }
        }
      if (max_val < PIVOT_EPS)
        return false;
      if (max_row != i)
        {
          int tp = pivot[i];
          pivot[i] = pivot[max_row];
          pivot[max_row] = tp;
          for (int c = 0; c < B; ++c)
            {
              scalar_t tv = LU[i][c];
              LU[i][c] = LU[max_row][c];
              LU[max_row][c] = tv;
            }
        }
      scalar_t inv_diag = SCALAR_ONE / LU[i][i];
      for (int r = i + 1; r < B; ++r)
        {
          scalar_t factor = LU[r][i] * inv_diag;
          LU[r][i] = factor;
          scalar_t* row_r = LU[r];
          const scalar_t* row_i = LU[i];
          for (int c = i + 1; c < B; ++c)
            row_r[c] -= factor * row_i[c];
        }
    }
  return true;
}

__attribute__ ((section (".sram_text"), noinline)) static void
lu_solve (const scalar_t LU[B][B], const int pivot[B], const scalar_t Y[B],
          scalar_t X[B])
{
  scalar_t temp[B];
  for (int i = 0; i < B; ++i)
    {
      scalar_t s = Y[pivot[i]];
      const scalar_t* row_i = LU[i];
      for (int j = 0; j < i; ++j)
        s -= row_i[j] * temp[j];
      temp[i] = s;
    }
  for (int i = B - 1; i >= 0; --i)
    {
      scalar_t s = temp[i];
      const scalar_t* row_i = LU[i];
      for (int j = i + 1; j < B; ++j)
        s -= row_i[j] * X[j];
      X[i] = s / row_i[i];
    }
}

__attribute__ ((section (".sram_text"), noinline)) static void
solve_block_rows (const scalar_t LU_T[B][B], const int pivot_T[B],
                  const scalar_t Src[B][B], scalar_t Dest[B][B])
{
  for (int r = 0; r < B; ++r)
    lu_solve (LU_T, pivot_T, Src[r], Dest[r]);
}

__attribute__ ((section (".sram_text"), noinline)) static void
mat_mul_sub (const scalar_t M[B][B], const scalar_t X[B][B],
             scalar_t Dest[B][B])
{
  for (int i = 0; i < B; ++i)
    {
      scalar_t* d = Dest[i];
      const scalar_t* mi = M[i];
      for (int k = 0; k < B; ++k)
        {
          scalar_t mik = mi[k];
          const scalar_t* xk = X[k];
          for (int j = 0; j < B; ++j)
            d[j] -= mik * xk[j];
        }
    }
}

__attribute__ ((section (".sram_text"), noinline)) static void
vec_mul_sub (const scalar_t M[B][B], const scalar_t v[B], scalar_t Dest[B])
{
  for (int i = 0; i < B; ++i)
    {
      scalar_t s = SCALAR_ZERO;
      const scalar_t* mi = M[i];
      for (int k = 0; k < B; ++k)
        s += mi[k] * v[k];
      Dest[i] -= s;
    }
}

/* ---- Stage 1: Generate N x N matrix A & RHS b = A * x_true ---- */
static void
generate_system (void)
{
  for (int i = 0; i < N; ++i)
    {
      s_x_true[i] = static_cast<scalar_t> (
          1.0 + 0.01 * static_cast<double> ((i % 200) - 100));
      s_b[i] = SCALAR_ZERO;
    }

  for (int br = 0; br < NUM_BLOCKS; ++br)
    {
      double row_abs_sum[B];
      for (int r = 0; r < B; ++r)
        row_abs_sum[r] = 0.0;

      for (int bc = 0; bc < NUM_BLOCKS; ++bc)
        {
          if (bc == br)
            continue;
          for (int r = 0; r < B; ++r)
            {
              int gr = br * B + r;
              double b_acc = 0.0;
              double abs_acc = 0.0;
              for (int c = 0; c < B; ++c)
                {
                  int gc = bc * B + c;
                  scalar_t v = offdiag_val (gr, gc);
                  s_Aij[0][r][c] = v;
                  abs_acc += std::fabs (static_cast<double> (v));
                  b_acc += static_cast<double> (v)
                           * static_cast<double> (s_x_true[gc]);
                }
              row_abs_sum[r] += abs_acc;
              s_b[gr] = static_cast<scalar_t> (static_cast<double> (s_b[gr])
                                               + b_acc);
            }
          set_block (br, bc, s_Aij[0]);
        }

      for (int r = 0; r < B; ++r)
        {
          int gr = br * B + r;
          double b_acc = 0.0;
          double abs_acc = row_abs_sum[r];
          for (int c = 0; c < B; ++c)
            {
              if (c == r)
                continue;
              int gc = br * B + c;
              scalar_t v = offdiag_val (gr, gc);
              s_Aij[0][r][c] = v;
              abs_acc += std::fabs (static_cast<double> (v));
              b_acc += static_cast<double> (v)
                       * static_cast<double> (s_x_true[gc]);
            }
          scalar_t diag = static_cast<scalar_t> (abs_acc + 5.0);
          s_Aij[0][r][r] = diag;
          s_b[gr] = static_cast<scalar_t> (
              static_cast<double> (s_b[gr]) + b_acc
              + static_cast<double> (diag) * static_cast<double> (s_x_true[gr]));
        }
      set_block (br, br, s_Aij[0]);

      if ((br + 1) % 6 == 0 || br + 1 == NUM_BLOCKS)
        aprintf ("  gen: %d/%d row-blocks (%lu KB written)\n", br + 1,
                 NUM_BLOCKS,
                 static_cast<unsigned long> (
                     (static_cast<uint32_t> (br + 1) * NUM_BLOCKS
                      * BLOCK_STRIDE)
                     >> 10));
    }

  std::memcpy (s_b_orig, s_b, sizeof s_b);
}

/* ---- Stage 2: Dual-Core SMP Parallel Blocked Solver Thread ---- */
static void*
solver_thread_func (void* arg)
{
  int core_id = static_cast<int> (reinterpret_cast<uintptr_t> (arg));

  /* Wait until os_main has applied cpu_affinity() and migrated us onto our
   * assigned core before touching per-core MPU/DWT or virtual memory! */
  while (!g_affinity_set || port_cpu_id () != static_cast<unsigned> (core_id))
    this_thread::yield ();

  /* Each Cortex-M33 core has its own private MPU and DWT cycle counter! */
  if (core_id == 1)
    {
      core_enable_dwt ();
      (void)smmu_mpu_install ();
    }

  /* Quick dual-core Tier C transparent pointer check across both cores. */
  g_barrier_lu.wait ();
  {
    volatile uint32_t* test_va = reinterpret_cast<volatile uint32_t*> (
        WIN_BASE + MATRIX_BYTES); /* scratch page right after matrix */
    test_va[core_id] = 0xC0DE0000u | static_cast<uint32_t> (core_id);
    __asm__ volatile ("dmb" ::: "memory");
    g_barrier_step.wait ();
    uint32_t other = test_va[1 - core_id];
    g_core_smp_check[core_id]
        = (other == (0xC0DE0000u | static_cast<uint32_t> (1 - core_id))) ? 1u
                                                                         : 0u;
  }
  g_barrier_lu.wait ();

  if (core_id == 0)
    g_solve_start_us = now_us64_core0 ();

  for (int k = 0; k < NUM_BLOCKS - 1; ++k)
    {
      /* Core 0 LU-decomposes A[k][k]^T into shared s_LU_k_T. */
      if (core_id == 0)
        {
          get_block (k, k, s_Akj[0]);
          for (int r = 0; r < B; ++r)
            for (int c = 0; c < B; ++c)
              s_M_panel[0][0][r][c] = s_Akj[0][c][r];
          if (!lu_decompose (s_M_panel[0][0], s_LU_k_T, s_piv_k_T))
            g_solver_ok = false;
        }

      g_barrier_lu.wait ();
      if (!g_solver_ok)
        break;

      /* Distribute 2-row panels alternating across Core 0 & Core 1! */
      int panel_idx = 0;
      for (int i0 = k + 1; i0 < NUM_BLOCKS; i0 += PANEL_ROWS, ++panel_idx)
        {
          if ((panel_idx % OS_NCPU) != core_id)
            continue;

          int cnt = NUM_BLOCKS - i0;
          if (cnt > PANEL_ROWS)
            cnt = PANEL_ROWS;

          for (int p = 0; p < cnt; ++p)
            {
              get_block (i0 + p, k, s_Aij[core_id]);
              solve_block_rows (s_LU_k_T, s_piv_k_T, s_Aij[core_id],
                                s_M_panel[core_id][p]);
              vec_mul_sub (s_M_panel[core_id][p], &s_b[k * B],
                           &s_b[(i0 + p) * B]);
            }

          for (int j = k + 1; j < NUM_BLOCKS; ++j)
            {
              get_block (k, j, s_Akj[core_id]);
              for (int p = 0; p < cnt; ++p)
                {
                  get_block (i0 + p, j, s_Aij[core_id]);
                  mat_mul_sub (s_M_panel[core_id][p], s_Akj[core_id],
                               s_Aij[core_id]);
                  set_block (i0 + p, j, s_Aij[core_id]);
                  g_core_mm_count[core_id] = g_core_mm_count[core_id] + 1u;
                }
            }
        }

      g_barrier_step.wait ();

      if (core_id == 0)
        {
          smmu_stats_t st;
          smmu_get_stats (&st);
          uint32_t el_ms
              = static_cast<uint32_t> ((now_us64_core0 () - g_solve_start_us)
                                       / 1000ull);
          aprintf ("  elim step %2d/%2d: %lu.%01lu s (c0=%lu c1=%lu MMs, "
                   "swap out %lu, in %lu)\n",
                   k + 1, NUM_BLOCKS - 1,
                   static_cast<unsigned long> (el_ms / 1000u),
                   static_cast<unsigned long> ((el_ms % 1000u) / 100u),
                   static_cast<unsigned long> (g_core_mm_count[0]),
                   static_cast<unsigned long> (g_core_mm_count[1]),
                   static_cast<unsigned long> (st.swap_outs),
                   static_cast<unsigned long> (st.swap_ins));
        }
    }

  /* Sequential block back-substitution on Core 0. */
  if (core_id == 0 && g_solver_ok)
    {
      for (int i = NUM_BLOCKS - 1; i >= 0; --i)
        {
          scalar_t rhs[B];
          for (int r = 0; r < B; ++r)
            rhs[r] = s_b[i * B + r];

          for (int j = i + 1; j < NUM_BLOCKS; ++j)
            {
              get_block (i, j, s_Aij[0]);
              vec_mul_sub (s_Aij[0], &s_x[j * B], rhs);
            }

          get_block (i, i, s_Akj[0]);
          if (!lu_decompose (s_Akj[0], s_LU_k_T, s_piv_k_T))
            {
              g_solver_ok = false;
              break;
            }
          lu_solve (s_LU_k_T, s_piv_k_T, rhs, &s_x[i * B]);
        }

      g_solve_end_us = now_us64_core0 ();
      g_solver_done = true;
    }

  g_barrier_lu.wait ();

  for (;;)
    sysclock.sleep_for (10000);
  return nullptr;
}

/* ---- Stage 3: Verify exact solution error & residual ||A*x - b||_inf ---- */
static void
verify_solution (double* out_max_err, double* out_sum_err, double* out_rel_res)
{
  double max_err = 0.0;
  double sum_err = 0.0;
  for (int i = 0; i < N; ++i)
    {
      double e = std::fabs (static_cast<double> (s_x[i])
                            - static_cast<double> (s_x_true[i]));
      sum_err += e;
      if (e > max_err)
        max_err = e;
    }

  double max_res = 0.0;
  double max_b = 0.0;
  for (int r = 0; r < N; ++r)
    {
      if ((r & 63) == 0)
        (void)now_us64_core0 ();
      double ax = 0.0;
      double abs_sum = 0.0;
      for (int c = 0; c < N; ++c)
        {
          if (c == r)
            continue;
          double v = static_cast<double> (offdiag_val (r, c));
          abs_sum += std::fabs (v);
          ax += v * static_cast<double> (s_x[c]);
        }
      ax += (abs_sum + 5.0) * static_cast<double> (s_x[r]);
      double res = std::fabs (ax - static_cast<double> (s_b_orig[r]));
      if (res > max_res)
        max_res = res;
      double ab = std::fabs (static_cast<double> (s_b_orig[r]));
      if (ab > max_b)
        max_b = ab;
    }

  *out_max_err = max_err;
  *out_sum_err = sum_err;
  *out_rel_res = (max_b > 0.0) ? (max_res / max_b) : max_res;
}

/* ---- Stage 4: Persist solved vector x[N] via SMMU_MAP_BACKEND ---- */
typedef struct saved_sol_hdr
{
  uint32_t magic;
  uint32_t n;
  uint32_t b;
  uint32_t solve_count;
  uint32_t solve_ms;
  uint32_t cores;
  double max_err;
  double rel_res;
} saved_sol_hdr_t;

static bool
persist_solution (const sd_info_t* sd, uint32_t solve_ms, double max_err,
                  double rel_res, uint32_t* out_count)
{
  const uint32_t kMagic = PERSIST_MAG;
  const uint32_t persist_bytes = 32u << 10;
  const uint32_t persist_lba
      = sd->swap_lba + ((sd->swap_bytes - persist_bytes) >> 9);

  smmu_backend_t pbe;
  sd_be_ctx_t pctx;
  if (smmu_backend_sdcard_init (&pbe, &pctx, persist_lba, persist_bytes, 0)
      != SMMU_OK)
    return false;

  smmu_space_t* g = smmu_global_space ();
  if (smmu_map (g, WIN_BASE, persist_bytes, SMMU_PROT_RW, SMMU_MAP_BACKEND,
                nullptr, &pbe, 0)
      != SMMU_OK)
    return false;

  saved_sol_hdr_t hdr;
  if (smmu_read (g, WIN_BASE, &hdr, sizeof hdr) != SMMU_OK)
    return false;
  uint32_t count
      = (hdr.magic == kMagic && hdr.n == N) ? (hdr.solve_count + 1u) : 1u;
  hdr.magic = kMagic;
  hdr.n = N;
  hdr.b = B;
  hdr.solve_count = count;
  hdr.solve_ms = solve_ms;
  hdr.cores = OS_NCPU;
  hdr.max_err = max_err;
  hdr.rel_res = rel_res;

  if (smmu_write (g, WIN_BASE, &hdr, sizeof hdr) != SMMU_OK)
    return false;
  if (smmu_write (g, WIN_BASE + 4096u, s_x, sizeof s_x) != SMMU_OK)
    return false;
  if (smmu_sync (g, WIN_BASE, persist_bytes) != SMMU_OK)
    return false;
  if (smmu_unmap (g, WIN_BASE, persist_bytes) != SMMU_OK)
    return false;

  if (smmu_map (g, WIN_BASE, persist_bytes, SMMU_PROT_READ, SMMU_MAP_BACKEND,
                nullptr, &pbe, 0)
      != SMMU_OK)
    return false;
  saved_sol_hdr_t chk;
  scalar_t x_chk[16];
  bool ok = (smmu_read (g, WIN_BASE, &chk, sizeof chk) == SMMU_OK)
            && (chk.magic == kMagic) && (chk.solve_count == count)
            && (smmu_read (g, WIN_BASE + 4096u, x_chk, sizeof x_chk) == SMMU_OK)
            && (std::memcmp (x_chk, s_x, sizeof x_chk) == 0);
  (void)smmu_unmap (g, WIN_BASE, persist_bytes);
  *out_count = count;
  return ok;
}

static void*
secondary_idle_func (void*)
{
  this_thread::thread ().priority (thread::priority::idle);
  for (;;)
    {
      __asm__ volatile ("dsb" ::: "memory");
      __asm__ volatile ("wfi");
      this_thread::yield ();
    }
  return nullptr;
}

int
os_main (int /*argc*/, char* /*argv*/[])
{
  this_thread::thread ().cpu_affinity (1u << 0);
  clock64_init ();

  g_barrier_lu.init (OS_NCPU, 2);
  g_barrier_step.init (OS_NCPU, 3);

  aprintf ("\n==========================================================\n");
  aprintf ("  µOS++ IIIe SMP (2-Core) + smmu %dx%d %s SD Solver\n", N, N,
           SCALAR_NAME);
  aprintf ("==========================================================\n");
  aprintf ("clk_sys %u MHz, cores=%d, N=%d, B=%d (%d blocks, panel=%d/core), "
           "matrix %lu KB (%lu.%lu MiB)\n",
           static_cast<unsigned> (app_cpu_hz () / 1000000u), OS_NCPU, N, B,
           NUM_BLOCKS * NUM_BLOCKS, PANEL_ROWS,
           static_cast<unsigned long> (MATRIX_BYTES >> 10),
           static_cast<unsigned long> (MATRIX_BYTES >> 20),
           static_cast<unsigned long> (
               ((MATRIX_BYTES & ((1u << 20) - 1u)) * 10u) >> 20));
  aprintf ("SRAM frames: %u KB (%u x 4 KB), window %u MB, PSRAM %s\n",
           static_cast<unsigned> (FRAMES_KB), static_cast<unsigned> (NFRAMES),
           static_cast<unsigned> (WIN_SIZE >> 20),
           platform_psram_ok () ? "8 MB ok" : "none");

  /* Launch Core 1 into the µOS++ IIIe SMP scheduler. */
  {
    thread::attributes attr = thread::initializer;
    attr.th_stack_address = s_idle1_stack;
    attr.th_stack_size_bytes = sizeof s_idle1_stack;
    os::rtos::scheduler::os_idle_thread_core[1]
        = new thread ("idle1", secondary_idle_func, nullptr, attr);
  }
  multicore::launch_core1 (port_smp_secondary_start, port_core1_stack_top ());
  port_smp_core0_ipi_enable ();
  aprintf ("µOS++ IIIe SMP: Core 0 + Core 1 active.\n");

  sd_info_t sd;
  int r = sd_init (&sd);
  if (r != 0 || !sd.has_swap_part || sd.swap_bytes < MATRIX_BYTES + (64u << 10))
    {
      aprintf ("ERROR: microSD init (%d) or MBR 0x82 swap partition missing!\n",
               r);
      aprintf ("RESULT: FAIL\n");
      app_exit (1);
    }
  aprintf ("microSD: %lu MiB (%s), SPI1 %lu.%lu MHz, swap %lu MiB "
           "(MBR part %u)\n",
           static_cast<unsigned long> (sd.capacity_mib),
           sd.sdhc ? "SDHC/SDXC" : "SDSC",
           static_cast<unsigned long> (sd.spi_hz / 1000000u),
           static_cast<unsigned long> ((sd.spi_hz % 1000000u) / 100000u),
           static_cast<unsigned long> (sd.swap_bytes >> 20),
           static_cast<unsigned> (sd.swap_part_idx));

  if (sd_clean_swap (&sd) != 0)
    {
      aprintf ("ERROR: sd_clean_swap failed\nRESULT: FAIL\n");
      app_exit (1);
    }
  aprintf ("microSD: swap partition cleaned (first + last 64 KB zeroed).\n");

  smmu_backend_t swap_be;
  sd_be_ctx_t swap_ctx;
  if (smmu_backend_sdcard_init (&swap_be, &swap_ctx, sd.swap_lba,
                                sd.swap_bytes, 0)
      != SMMU_OK)
    {
      aprintf ("ERROR: smmu_backend_sdcard_init failed\nRESULT: FAIL\n");
      app_exit (1);
    }

  smmu_config_t cfg = {
    .window_base = WIN_BASE,
    .window_size = WIN_SIZE,
    .page_shift = PAGE_SHIFT,
    .frame_memory = s_frames,
    .frame_desc = s_fdesc,
    .nframes = NFRAMES,
    .swap = &swap_be,
    .swap_bitmap = s_swap_bitmap,
    .global_pte = s_global_pte,
    .mpu_region = 6,
  };
  if (smmu_init (&cfg) != SMMU_OK || smmu_mpu_install () != SMMU_OK)
    {
      aprintf ("ERROR: smmu_init / mpu_install failed\nRESULT: FAIL\n");
      app_exit (1);
    }

  /* Map matrix + 1 scratch page for dual-core Tier C coherence test. */
  smmu_space_t* g = smmu_global_space ();
  const uint32_t total_map = MATRIX_BYTES + PAGE_SIZE;
  if (smmu_map (g, WIN_BASE, total_map, SMMU_PROT_RW, SMMU_MAP_ANON, nullptr,
                nullptr, 0)
      != SMMU_OK)
    {
      aprintf ("ERROR: smmu_map failed\nRESULT: FAIL\n");
      app_exit (1);
    }

  aprintf ("\n[Stage 1] Generating %dx%d diagonally dominant %s matrix "
           "(%lu KB)...\n",
           N, N, SCALAR_NAME, static_cast<unsigned long> (MATRIX_BYTES >> 10));
  smmu_reset_stats ();
  uint64_t t0 = now_us64_core0 ();
  generate_system ();
  uint32_t gen_ms = static_cast<uint32_t> ((now_us64_core0 () - t0) / 1000ull);
  smmu_stats_t st_gen;
  smmu_get_stats (&st_gen);
  aprintf ("  generated in %lu.%03lu s (%lu SD swap-outs)\n",
           static_cast<unsigned long> (gen_ms / 1000u),
           static_cast<unsigned long> (gen_ms % 1000u),
           static_cast<unsigned long> (st_gen.swap_outs));

  aprintf ("\n[Stage 2] Launching Dual-Core µOS++ IIIe SMP Blocked Solver...\n");
  smmu_reset_stats ();
  g_solver_done = false;
  g_solver_ok = true;
  g_affinity_set = false;
  for (int c = 0; c < OS_NCPU; ++c)
    {
      thread::attributes attr = thread::initializer;
      attr.th_stack_address = s_solver_stacks[c];
      attr.th_stack_size_bytes = sizeof s_solver_stacks[c];
      std::snprintf (s_solver_names[c], sizeof s_solver_names[c], "solver_c%d",
                     c);
      s_solver_threads[c]
          = new thread (s_solver_names[c], solver_thread_func,
                        reinterpret_cast<void*> (static_cast<uintptr_t> (c)),
                        attr);
      s_solver_threads[c]->cpu_affinity (1u << c);
    }
  __asm__ volatile ("dmb" ::: "memory");
  g_affinity_set = true;

  while (!g_solver_done && g_solver_ok && !g_core1_faulted)
    sysclock.sleep_for (50);

  if (g_core1_faulted)
    {
      aprintf ("%sRESULT: FAIL\n", g_core1_fault_buf);
      app_exit (1);
    }

  uint32_t solve_ms
      = static_cast<uint32_t> ((g_solve_end_us - g_solve_start_us) / 1000ull);
  smmu_stats_t st_solve;
  smmu_get_stats (&st_solve);
  sd_activity_led_off ();

  if (!g_solver_ok)
    {
      aprintf ("ERROR: solver failed (singular pivot)!\nRESULT: FAIL\n");
      app_exit (1);
    }
  aprintf ("  dual-core Tier C smmu coherence: core0=%lu core1=%lu (%s)\n",
           static_cast<unsigned long> (g_core_smp_check[0]),
           static_cast<unsigned long> (g_core_smp_check[1]),
           (g_core_smp_check[0] && g_core_smp_check[1]) ? "ok" : "FAIL");
  aprintf ("  solved in %lu.%03lu s (core0=%lu MMs, core1=%lu MMs, "
           "swap out %lu, in %lu, SD err %lu)\n",
           static_cast<unsigned long> (solve_ms / 1000u),
           static_cast<unsigned long> (solve_ms % 1000u),
           static_cast<unsigned long> (g_core_mm_count[0]),
           static_cast<unsigned long> (g_core_mm_count[1]),
           static_cast<unsigned long> (st_solve.swap_outs),
           static_cast<unsigned long> (st_solve.swap_ins),
           static_cast<unsigned long> (swap_ctx.io_errors));

  (void)smmu_unmap (g, WIN_BASE, total_map);

  aprintf ("\n[Stage 3] Verifying solution vs exact x_true & residual "
           "||A*x - b||...\n");
  t0 = now_us64_core0 ();
  double max_err = 0.0, sum_err = 0.0, rel_res = 0.0;
  verify_solution (&max_err, &sum_err, &rel_res);
  uint32_t ver_ms = static_cast<uint32_t> ((now_us64_core0 () - t0) / 1000ull);

  char s_max[24], s_sum[24], s_res[24];
  fmt_sci (s_max, sizeof s_max, max_err);
  fmt_sci (s_sum, sizeof s_sum, sum_err);
  fmt_sci (s_res, sizeof s_res, rel_res);

  aprintf ("  sample solutions:\n");
  int samples[4] = { 0, N / 3, (2 * N) / 3, N - 1 };
  for (int i = 0; i < 4; ++i)
    {
      int idx = samples[i];
      char vx[24], vt[24], ve[24];
      fmt_fixed4 (vx, sizeof vx, static_cast<double> (s_x[idx]));
      fmt_fixed4 (vt, sizeof vt, static_cast<double> (s_x_true[idx]));
      fmt_sci (ve, sizeof ve,
               std::fabs (static_cast<double> (s_x[idx])
                          - static_cast<double> (s_x_true[idx])));
      aprintf ("    x[%4d] = %s  (exact %s, err %s)\n", idx, vx, vt, ve);
    }
  aprintf ("  Max |x - x_true| : %s\n", s_max);
  aprintf ("  Sum |x - x_true| : %s\n", s_sum);
  aprintf ("  Rel residual     : %s  (verified in %lu.%03lu s)\n", s_res,
           static_cast<unsigned long> (ver_ms / 1000u),
           static_cast<unsigned long> (ver_ms % 1000u));

  aprintf ("\n[Stage 4] Persisting solved x[%d] to microSD via "
           "SMMU_MAP_BACKEND...\n",
           N);
  uint32_t persist_cnt = 0;
  bool persist_ok
      = persist_solution (&sd, solve_ms, max_err, rel_res, &persist_cnt);
  sd_activity_led_off ();
  aprintf ("  persistent x[%d] saved & verified: %s (solve count = %lu)\n", N,
           persist_ok ? "ok" : "FAIL",
           static_cast<unsigned long> (persist_cnt));

  bool pass = g_core_smp_check[0] && g_core_smp_check[1]
              && (g_core_mm_count[0] > 0u) && (g_core_mm_count[1] > 0u)
              && (max_err < PASS_TOL) && (rel_res < PASS_TOL)
              && (swap_ctx.io_errors == 0u) && persist_ok
              && (smmu_free_frames () == NFRAMES);
  aprintf ("\nSummary: 2-core SMP N=%d %s (%lu KB), gen %lu.%01lu s, "
           "solve %lu.%01lu s, c0/c1=%lu/%lu MMs, SD %lu rd / %lu wr (%lu err), "
           "frames %lu/%u free\n",
           N, SCALAR_NAME, static_cast<unsigned long> (MATRIX_BYTES >> 10),
           static_cast<unsigned long> (gen_ms / 1000u),
           static_cast<unsigned long> ((gen_ms % 1000u) / 100u),
           static_cast<unsigned long> (solve_ms / 1000u),
           static_cast<unsigned long> ((solve_ms % 1000u) / 100u),
           static_cast<unsigned long> (g_core_mm_count[0]),
           static_cast<unsigned long> (g_core_mm_count[1]),
           static_cast<unsigned long> (swap_ctx.reads),
           static_cast<unsigned long> (swap_ctx.writes),
           static_cast<unsigned long> (swap_ctx.io_errors),
           static_cast<unsigned long> (smmu_free_frames ()),
           static_cast<unsigned> (NFRAMES));
  aprintf ("RESULT: %s\n", pass ? "PASS" : "FAIL");
  app_exit (pass ? 0 : 1);
}
