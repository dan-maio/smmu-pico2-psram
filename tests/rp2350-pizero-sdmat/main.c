/*
 * main.c - Single-CPU Blocked 1500 x 1500 double Linear Solver (A * x = b)
 *          on the Waveshare RP2350-PiZero using 1 GB microSD-backed smmu!
 *
 * Adapted from micro-os-plus-iii `smp-mat-test` (block Gaussian elimination
 * with B x B LU diagonal pivots + block back-substitution), scaled up to:
 *   N = 1500, double (8 bytes) -> A is 18,000,000 B (17.17 MiB)!
 *   (34.6x larger than 520 KB SRAM and 2.15x larger than 8 MB PSRAM!)
 *
 * Key embedded-MMU optimizations:
 *   1. Block-tiled virtual storage: each B x B double block (B = 50 ->
 *      20,000 B) is stored contiguously in 5 x 4 KB pages (20,480 B/block;
 *      900 blocks = 17.58 MiB) inside the 24 MB smmu window backed by the
 *      1 GB microSD swap partition. Eliminates 30x row-major page thrashing.
 *   2. 4-row panel blocking (PANEL_ROWS = 4): computes 4 multiplier blocks
 *      M_ik at a time so each pivot-row block A[k][j] is fetched once per
 *      4 rows (4x fewer pivot-row SD reads).
 *   3. Zero-transpose-matrix solve_block_rows(): solves A_kk^T * M_ik^T = A_ik^T
 *      row-by-row directly in SRAM, saving 40 KB of scratch buffers.
 *   4. Dual ground-truth verification: checks max|x - x_true| AND regenerates
 *      A on the fly to compute the exact residual ||A*x - b||_inf / ||b||_inf
 *      (double precision: < 1e-11), then persists the solved vector x[N] onto
 *      the microSD via SMMU_MAP_BACKEND + smmu_sync().
 *
 * Configurable at build time:
 *   make                 -> N=1500, B=50 (full 17.58 MiB double matrix, 250 MHz)
 *   make MAT_N=300       -> quick 300x300 sanity build
 */

#include "sdcard.h"

#include <smmu/smmu.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

extern void aprintf (const char* fmt, ...);
extern void app_exit (int code);
extern uint32_t app_cycles (void);
extern uint32_t app_cpu_hz (void);
extern uint32_t app_us_from_cycles (uint32_t cyc);
extern bool platform_init (void);

#ifndef MAT_N
#define MAT_N 1500
#endif
#ifndef MAT_B
#define MAT_B 50
#endif
#if (MAT_N % MAT_B) != 0
#error "MAT_N must be divisible by MAT_B"
#endif

#define N          MAT_N
#define B          MAT_B
#define NUM_BLOCKS (N / B) /* 30 for N=1500, B=50 */
#define PANEL_ROWS 4       /* 4-row panel blocking for 4x fewer A_kj reads */

#define PAGE_SHIFT 12
#define PAGE_SIZE  (1u << PAGE_SHIFT) /* 4096 B */

/* Block-tiled stride: round B*B*sizeof(double) up to a multiple of 4 KB.
 * For B=50: 50*50*8 = 20,000 B -> 20,480 B (5 exact 4 KB pages). */
#define BLOCK_BYTES  (B * B * (uint32_t)sizeof (double))
#define BLOCK_STRIDE (((BLOCK_BYTES + PAGE_SIZE - 1u) / PAGE_SIZE) * PAGE_SIZE)
#define MATRIX_BYTES ((uint32_t)NUM_BLOCKS * (uint32_t)NUM_BLOCKS * BLOCK_STRIDE)

#define WIN_BASE 0x60000000u
#define WIN_SIZE (24u << 20) /* 24 MB virtual window (6,144 x 4 KB pages) */

#ifndef FRAMES_KB
#define FRAMES_KB 160
#endif
#define NFRAMES ((FRAMES_KB * 1024u) >> PAGE_SHIFT)
#define NPAGES  (WIN_SIZE >> PAGE_SHIFT)

_Static_assert (MATRIX_BYTES <= WIN_SIZE,
                "Block-tiled matrix exceeds 24 MB virtual window");

/* ---- 64-bit wrap-safe microsecond wall clock built on DWT CYCCNT ----
 * At 250 MHz, 32-bit CYCCNT wraps every 17.18 s; calling now_us64() inside
 * get_block/set_block/verify keeps it updated every few milliseconds. */
static uint64_t g_cyc64 = 0;
static uint32_t g_cyc_last = 0;

static void
clock64_init (void)
{
  g_cyc_last = app_cycles ();
  g_cyc64 = 0;
}

static uint64_t
now_us64 (void)
{
  uint32_t cur = app_cycles ();
  g_cyc64 += (uint32_t)(cur - g_cyc_last);
  g_cyc_last = cur;
  return (g_cyc64 * 1000000ull) / app_cpu_hz ();
}

/* Fixed-point scientific formatter (nano.specs omits %e / %f). */
static void
fmt_sci (char* out, size_t n, double v)
{
  if (v == 0.0)
    {
      strncpy (out, "0.000e+00", n);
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
  uint32_t scaled = (uint32_t)(v * 1000.0 + 0.5);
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
      out[i++] = (char)('0' + (scaled / 1000u) % 10u);
      out[i++] = '.';
      out[i++] = (char)('0' + (scaled / 100u) % 10u);
      out[i++] = (char)('0' + (scaled / 10u) % 10u);
      out[i++] = (char)('0' + scaled % 10u);
      out[i++] = 'e';
      out[i++] = sign;
      out[i++] = (char)('0' + (aexp / 10) % 10);
      out[i++] = (char)('0' + aexp % 10);
    }
  out[i] = '\0';
}

static void
fmt_fixed4 (char* out, size_t n, double v)
{
  bool neg = v < 0.0;
  if (neg)
    v = -v;
  uint32_t ip = (uint32_t)v;
  uint32_t fp = (uint32_t)((v - (double)ip) * 10000.0 + 0.5);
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
      tmp[t++] = (char)('0' + ip % 10u);
      ip /= 10u;
    }
  while (ip != 0u && t < sizeof tmp);
  while (t > 0 && i + 1 < n)
    out[i++] = tmp[--t];
  if (i + 5 < n)
    {
      out[i++] = '.';
      out[i++] = (char)('0' + (fp / 1000u) % 10u);
      out[i++] = (char)('0' + (fp / 100u) % 10u);
      out[i++] = (char)('0' + (fp / 10u) % 10u);
      out[i++] = (char)('0' + fp % 10u);
    }
  out[i] = '\0';
}

/* ---- Static SRAM allocations (~484 KB / 520 KB SRAM) ---- */
static uint8_t s_frames[NFRAMES * PAGE_SIZE] __attribute__ ((aligned (16)));
static smmu_frame_t s_fdesc[NFRAMES];
static smmu_pte_t s_global_pte[NPAGES];                     /* 48 KB */
static uint32_t s_swap_bitmap[SMMU_MAX_SWAP_SLOTS / 32u];   /* 32 KB = 1 GB */

/* Solver SRAM workspaces (4 x 20 KB panel + 3 x 20 KB scratch = 140 KB). */
static double s_M_panel[PANEL_ROWS][B][B];
static double s_LU_k_T[B][B];
static double s_Akj[B][B];
static double s_Aij[B][B];
static int s_piv_k_T[B];

/* Right-hand side, solved x, and planted exact solution x_true (36 KB). */
static double s_b[N];
static double s_b_orig[N];
static double s_x[N];
static double s_x_true[N];

/* ---- Deterministic, strictly diagonally dominant matrix entry A(r, c) ----
 * Matches smp-mat-test's structure: off-diagonals in [-5.0, +5.0],
 * diagonal = sum(|off-diag|) + 5.0 -> guaranteed well-conditioned & nonsingular,
 * and O(1) reproducible per element for exact residual verification! */
static inline double
offdiag_val (int r, int c)
{
  uint32_t h = ((uint32_t)r * 2654435761u) ^ ((uint32_t)c * 2246822519u)
               ^ 0x5A3C9E17u;
  h ^= h >> 16;
  h *= 0x7FEB352Du;
  h ^= h >> 15;
  h *= 0x846CA68Bu;
  h ^= h >> 16;
  /* Map 24-bit integer smoothly onto [-5.0, +5.0]. */
  return -5.0 + ((double)(h & 0xFFFFFFu) * (10.0 / 16777215.0));
}

/* ---- Block-tiled virtual matrix access via smmu_read / smmu_write ---- */
static inline uint32_t
block_va (int br, int bc)
{
  return WIN_BASE
         + ((uint32_t)br * (uint32_t)NUM_BLOCKS + (uint32_t)bc) * BLOCK_STRIDE;
}

static void
get_block (int br, int bc, double dst[B][B])
{
  (void)now_us64 ();
  int r = smmu_read (smmu_global_space (), block_va (br, bc), dst, BLOCK_BYTES);
  if (r != SMMU_OK)
    {
      aprintf ("\nERROR: smmu_read block (%d,%d) failed (%d)\n", br, bc, r);
      aprintf ("RESULT: FAIL\n");
      app_exit (1);
    }
}

static void
set_block (int br, int bc, const double src[B][B])
{
  (void)now_us64 ();
  int r = smmu_write (smmu_global_space (), block_va (br, bc), src,
                      BLOCK_BYTES);
  if (r != SMMU_OK)
    {
      aprintf ("\nERROR: smmu_write block (%d,%d) failed (%d)\n", br, bc, r);
      aprintf ("RESULT: FAIL\n");
      app_exit (1);
    }
}

/* ---- Dense B x B double LU & BLAS-3 kernels (exact port of smp-mat-test) */
static bool
lu_decompose (const double M[B][B], double LU[B][B], int pivot[B])
{
  memcpy (LU, M, BLOCK_BYTES);
  for (int i = 0; i < B; ++i)
    pivot[i] = i;

  for (int i = 0; i < B; ++i)
    {
      double max_val = 0.0;
      int max_row = i;
      for (int r = i; r < B; ++r)
        {
          double v = fabs (LU[r][i]);
          if (v > max_val)
            {
              max_val = v;
              max_row = r;
            }
        }
      if (max_val < 1e-14)
        return false;
      if (max_row != i)
        {
          int tp = pivot[i];
          pivot[i] = pivot[max_row];
          pivot[max_row] = tp;
          for (int c = 0; c < B; ++c)
            {
              double tv = LU[i][c];
              LU[i][c] = LU[max_row][c];
              LU[max_row][c] = tv;
            }
        }
      double inv_diag = 1.0 / LU[i][i];
      for (int r = i + 1; r < B; ++r)
        {
          double factor = LU[r][i] * inv_diag;
          LU[r][i] = factor;
          double* row_r = LU[r];
          const double* row_i = LU[i];
          for (int c = i + 1; c < B; ++c)
            row_r[c] -= factor * row_i[c];
        }
    }
  return true;
}

static void
lu_solve (const double LU[B][B], const int pivot[B], const double Y[B],
          double X[B])
{
  double temp[B];
  for (int i = 0; i < B; ++i)
    {
      double s = Y[pivot[i]];
      const double* row_i = LU[i];
      for (int j = 0; j < i; ++j)
        s -= row_i[j] * temp[j];
      temp[i] = s;
    }
  for (int i = B - 1; i >= 0; --i)
    {
      double s = temp[i];
      const double* row_i = LU[i];
      for (int j = i + 1; j < B; ++j)
        s -= row_i[j] * X[j];
      X[i] = s / row_i[i];
    }
}

/* Solve M * A_kk = Src  <=>  A_kk^T * (row r of M)^T = (row r of Src)^T.
 * Identical math to smp-mat-test's solve_block_transpose(), with zero extra
 * transpose scratch matrices! */
static void
solve_block_rows (const double LU_T[B][B], const int pivot_T[B],
                  const double Src[B][B], double Dest[B][B])
{
  for (int r = 0; r < B; ++r)
    lu_solve (LU_T, pivot_T, Src[r], Dest[r]);
}

/* Dest -= M * X  (unit-stride i-k-j loop order for maximum SRAM speed). */
static void
mat_mul_sub (const double M[B][B], const double X[B][B], double Dest[B][B])
{
  for (int i = 0; i < B; ++i)
    {
      double* d = Dest[i];
      const double* mi = M[i];
      for (int k = 0; k < B; ++k)
        {
          double mik = mi[k];
          const double* xk = X[k];
          for (int j = 0; j < B; ++j)
            d[j] -= mik * xk[j];
        }
    }
}

static void
vec_mul_sub (const double M[B][B], const double v[B], double Dest[B])
{
  for (int i = 0; i < B; ++i)
    {
      double s = 0.0;
      const double* mi = M[i];
      for (int k = 0; k < B; ++k)
        s += mi[k] * v[k];
      Dest[i] -= s;
    }
}

/* ---- Stage 1: Generate 1500x1500 double matrix A & RHS b = A * x_true ---- */
static void
generate_system (void)
{
  for (int i = 0; i < N; ++i)
    {
      s_x_true[i] = 1.0 + 0.01 * (double)((i % 200) - 100);
      s_b[i] = 0.0;
    }

  /* Row-block by row-block: compute off-diagonal blocks, accumulate row
   * absolute sums for strict diagonal dominance, then emit diagonal block. */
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
                  double v = offdiag_val (gr, gc);
                  s_Aij[r][c] = v;
                  abs_acc += fabs (v);
                  b_acc += v * s_x_true[gc];
                }
              row_abs_sum[r] += abs_acc;
              s_b[gr] += b_acc;
            }
          set_block (br, bc, s_Aij);
        }

      /* Now generate diagonal block (br, br) with strict diagonal dominance. */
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
              double v = offdiag_val (gr, gc);
              s_Aij[r][c] = v;
              abs_acc += fabs (v);
              b_acc += v * s_x_true[gc];
            }
          double diag = abs_acc + 5.0;
          s_Aij[r][r] = diag;
          s_b[gr] += b_acc + diag * s_x_true[gr];
        }
      set_block (br, br, s_Aij);

      if ((br + 1) % 6 == 0 || br + 1 == NUM_BLOCKS)
        aprintf ("  gen: %d/%d row-blocks (%lu KB written)\n", br + 1,
                 NUM_BLOCKS,
                 (unsigned long)(((uint32_t)(br + 1) * NUM_BLOCKS
                                  * BLOCK_STRIDE)
                                 >> 10));
    }

  memcpy (s_b_orig, s_b, sizeof s_b);
}

/* ---- Stage 2: Blocked Gaussian Elimination + Block Back-Substitution ---- */
static bool
solve_blocked (void)
{
  uint64_t t_start = now_us64 ();

  for (int k = 0; k < NUM_BLOCKS - 1; ++k)
    {
      /* 1. LU-decompose transpose of diagonal pivot block A[k][k]. */
      get_block (k, k, s_Akj);
      for (int r = 0; r < B; ++r)
        for (int c = 0; c < B; ++c)
          s_M_panel[0][r][c] = s_Akj[c][r];
      if (!lu_decompose (s_M_panel[0], s_LU_k_T, s_piv_k_T))
        return false;

      /* 2. Eliminate trailing submatrix in panels of PANEL_ROWS (4) rows. */
      for (int i0 = k + 1; i0 < NUM_BLOCKS; i0 += PANEL_ROWS)
        {
          int cnt = NUM_BLOCKS - i0;
          if (cnt > PANEL_ROWS)
            cnt = PANEL_ROWS;

          for (int p = 0; p < cnt; ++p)
            {
              get_block (i0 + p, k, s_Aij);
              solve_block_rows (s_LU_k_T, s_piv_k_T, s_Aij, s_M_panel[p]);
              vec_mul_sub (s_M_panel[p], &s_b[k * B], &s_b[(i0 + p) * B]);
            }

          for (int j = k + 1; j < NUM_BLOCKS; ++j)
            {
              get_block (k, j, s_Akj);
              for (int p = 0; p < cnt; ++p)
                {
                  get_block (i0 + p, j, s_Aij);
                  mat_mul_sub (s_M_panel[p], s_Akj, s_Aij);
                  set_block (i0 + p, j, s_Aij);
                }
            }
        }

      smmu_stats_t st;
      smmu_get_stats (&st);
      uint32_t el_ms = (uint32_t)((now_us64 () - t_start) / 1000ull);
      aprintf ("  elim step %2d/%2d: %lu.%01lu s (swap out %lu, in %lu)\n",
               k + 1, NUM_BLOCKS - 1, (unsigned long)(el_ms / 1000u),
               (unsigned long)((el_ms % 1000u) / 100u),
               (unsigned long)st.swap_outs, (unsigned long)st.swap_ins);
    }

  /* 3. Block back-substitution: solve upper-triangular block system U * x = b. */
  for (int i = NUM_BLOCKS - 1; i >= 0; --i)
    {
      double rhs[B];
      for (int r = 0; r < B; ++r)
        rhs[r] = s_b[i * B + r];

      for (int j = i + 1; j < NUM_BLOCKS; ++j)
        {
          get_block (i, j, s_Aij);
          vec_mul_sub (s_Aij, &s_x[j * B], rhs);
        }

      get_block (i, i, s_Akj);
      if (!lu_decompose (s_Akj, s_LU_k_T, s_piv_k_T))
        return false;
      lu_solve (s_LU_k_T, s_piv_k_T, rhs, &s_x[i * B]);
    }

  return true;
}

/* ---- Stage 3: Verify exact solution error & residual ||A*x - b||_inf ---- */
static void
verify_solution (double* out_max_err, double* out_sum_err, double* out_rel_res)
{
  double max_err = 0.0;
  double sum_err = 0.0;
  for (int i = 0; i < N; ++i)
    {
      double e = fabs (s_x[i] - s_x_true[i]);
      sum_err += e;
      if (e > max_err)
        max_err = e;
    }

  /* Compute exact residual ||A*x - b_orig||_inf by regenerating A on the fly
   * (zero extra storage; proves the solved x truly satisfies A * x = b). */
  double max_res = 0.0;
  double max_b = 0.0;
  for (int r = 0; r < N; ++r)
    {
      if ((r & 63) == 0)
        (void)now_us64 ();
      double ax = 0.0;
      double abs_sum = 0.0;
      for (int c = 0; c < N; ++c)
        {
          if (c == r)
            continue;
          double v = offdiag_val (r, c);
          abs_sum += fabs (v);
          ax += v * s_x[c];
        }
      ax += (abs_sum + 5.0) * s_x[r];
      double res = fabs (ax - s_b_orig[r]);
      if (res > max_res)
        max_res = res;
      double ab = fabs (s_b_orig[r]);
      if (ab > max_b)
        max_b = ab;
    }

  *out_max_err = max_err;
  *out_sum_err = sum_err;
  *out_rel_res = (max_b > 0.0) ? (max_res / max_b) : max_res;
}

/* ---- Stage 4: Persist solved vector x[N] on microSD via SMMU_MAP_BACKEND */
typedef struct saved_sol_hdr
{
  uint32_t magic;
  uint32_t n;
  uint32_t b;
  uint32_t solve_count;
  uint32_t solve_ms;
  uint32_t pad;
  double max_err;
  double rel_res;
} saved_sol_hdr_t;

static bool
persist_solution (const sd_info_t* sd, uint32_t solve_ms, double max_err,
                  double rel_res, uint32_t* out_count)
{
  const uint32_t kMagic = 0x4D415444u; /* "MATD" */
  /* Reserve top 32 KB of Partition 2 for persistent header + x[1500] (12 KB). */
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
                NULL, &pbe, 0)
      != SMMU_OK)
    return false;

  saved_sol_hdr_t hdr;
  if (smmu_read (g, WIN_BASE, &hdr, sizeof hdr) != SMMU_OK)
    return false;
  uint32_t count = (hdr.magic == kMagic && hdr.n == N) ? (hdr.solve_count + 1u)
                                                       : 1u;
  hdr.magic = kMagic;
  hdr.n = N;
  hdr.b = B;
  hdr.solve_count = count;
  hdr.solve_ms = solve_ms;
  hdr.pad = 0;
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

  /* Cold remap read-only from SD card to verify persisted solution vector! */
  if (smmu_map (g, WIN_BASE, persist_bytes, SMMU_PROT_READ, SMMU_MAP_BACKEND,
                NULL, &pbe, 0)
      != SMMU_OK)
    return false;
  saved_sol_hdr_t chk;
  double x_chk[16];
  bool ok = (smmu_read (g, WIN_BASE, &chk, sizeof chk) == SMMU_OK)
            && (chk.magic == kMagic) && (chk.solve_count == count)
            && (smmu_read (g, WIN_BASE + 4096u, x_chk, sizeof x_chk) == SMMU_OK)
            && (memcmp (x_chk, s_x, sizeof x_chk) == 0);
  (void)smmu_unmap (g, WIN_BASE, persist_bytes);
  *out_count = count;
  return ok;
}

int
main (void)
{
  bool psram_ok = platform_init ();
  clock64_init ();

  aprintf ("\n==========================================================\n");
  aprintf ("  smmu Blocked %dx%d double Linear Solver (microSD Swap)\n", N, N);
  aprintf ("==========================================================\n");
  aprintf ("clk_sys %u MHz, N=%d, B=%d (%d blocks, panel=%d), "
           "matrix %lu KB (%lu.%lu MiB)\n",
           (unsigned)(app_cpu_hz () / 1000000u), N, B, NUM_BLOCKS * NUM_BLOCKS,
           PANEL_ROWS, (unsigned long)(MATRIX_BYTES >> 10),
           (unsigned long)(MATRIX_BYTES >> 20),
           (unsigned long)(((MATRIX_BYTES & ((1u << 20) - 1u)) * 10u) >> 20));
  aprintf ("SRAM frames: %u KB (%u x 4 KB), window %u MB, PSRAM %s\n",
           (unsigned)FRAMES_KB, (unsigned)NFRAMES, (unsigned)(WIN_SIZE >> 20),
           psram_ok ? "8 MB ok" : "none");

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
           (unsigned long)sd.capacity_mib, sd.sdhc ? "SDHC/SDXC" : "SDSC",
           (unsigned long)(sd.spi_hz / 1000000u),
           (unsigned long)((sd.spi_hz % 1000000u) / 100000u),
           (unsigned long)(sd.swap_bytes >> 20), (unsigned)sd.swap_part_idx);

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

  smmu_space_t* g = smmu_global_space ();
  if (smmu_map (g, WIN_BASE, MATRIX_BYTES, SMMU_PROT_RW, SMMU_MAP_ANON, NULL,
                NULL, 0)
      != SMMU_OK)
    {
      aprintf ("ERROR: smmu_map matrix failed\nRESULT: FAIL\n");
      app_exit (1);
    }

  aprintf ("\n[Stage 1] Generating %dx%d diagonally dominant double matrix "
           "(%lu KB)...\n",
           N, N, (unsigned long)(MATRIX_BYTES >> 10));
  smmu_reset_stats ();
  uint64_t t0 = now_us64 ();
  generate_system ();
  uint32_t gen_ms = (uint32_t)((now_us64 () - t0) / 1000ull);
  smmu_stats_t st_gen;
  smmu_get_stats (&st_gen);
  aprintf ("  generated in %lu.%03lu s (%lu SD swap-outs)\n",
           (unsigned long)(gen_ms / 1000u), (unsigned long)(gen_ms % 1000u),
           (unsigned long)st_gen.swap_outs);

  aprintf ("\n[Stage 2] Single-CPU Blocked Elimination + Back-Substitution...\n");
  smmu_reset_stats ();
  t0 = now_us64 ();
  bool ok = solve_blocked ();
  uint32_t solve_ms = (uint32_t)((now_us64 () - t0) / 1000ull);
  smmu_stats_t st_solve;
  smmu_get_stats (&st_solve);
  sd_activity_led_off ();

  if (!ok)
    {
      aprintf ("ERROR: singular pivot encountered!\nRESULT: FAIL\n");
      app_exit (1);
    }
  aprintf ("  solved in %lu.%03lu s (swap out %lu, swap in %lu, "
           "SD errors %lu)\n",
           (unsigned long)(solve_ms / 1000u),
           (unsigned long)(solve_ms % 1000u),
           (unsigned long)st_solve.swap_outs,
           (unsigned long)st_solve.swap_ins,
           (unsigned long)swap_ctx.io_errors);

  /* Unmap matrix before persisting solution vector. */
  (void)smmu_unmap (g, WIN_BASE, MATRIX_BYTES);

  aprintf ("\n[Stage 3] Verifying solution vs exact x_true & residual "
           "||A*x - b||...\n");
  t0 = now_us64 ();
  double max_err = 0.0, sum_err = 0.0, rel_res = 0.0;
  verify_solution (&max_err, &sum_err, &rel_res);
  uint32_t ver_ms = (uint32_t)((now_us64 () - t0) / 1000ull);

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
      fmt_fixed4 (vx, sizeof vx, s_x[idx]);
      fmt_fixed4 (vt, sizeof vt, s_x_true[idx]);
      fmt_sci (ve, sizeof ve, fabs (s_x[idx] - s_x_true[idx]));
      aprintf ("    x[%4d] = %s  (exact %s, err %s)\n", idx, vx, vt, ve);
    }
  aprintf ("  Max |x - x_true| : %s\n", s_max);
  aprintf ("  Sum |x - x_true| : %s\n", s_sum);
  aprintf ("  Rel residual     : %s  (verified in %lu.%03lu s)\n", s_res,
           (unsigned long)(ver_ms / 1000u), (unsigned long)(ver_ms % 1000u));

  aprintf ("\n[Stage 4] Persisting solved x[%d] to microSD via "
           "SMMU_MAP_BACKEND...\n",
           N);
  uint32_t persist_cnt = 0;
  bool persist_ok
      = persist_solution (&sd, solve_ms, max_err, rel_res, &persist_cnt);
  sd_activity_led_off ();
  aprintf ("  persistent x[%d] saved & verified: %s (solve count = %lu)\n", N,
           persist_ok ? "ok" : "FAIL", (unsigned long)persist_cnt);

  bool pass = (max_err < 1e-9) && (rel_res < 1e-9) && (swap_ctx.io_errors == 0)
              && persist_ok && (smmu_free_frames () == NFRAMES);
  aprintf ("\nSummary: N=%d double (%lu KB), gen %lu.%01lu s, solve %lu.%01lu s, "
           "SD %lu rd / %lu wr (%lu err), frames %lu/%u free\n",
           N, (unsigned long)(MATRIX_BYTES >> 10),
           (unsigned long)(gen_ms / 1000u),
           (unsigned long)((gen_ms % 1000u) / 100u),
           (unsigned long)(solve_ms / 1000u),
           (unsigned long)((solve_ms % 1000u) / 100u),
           (unsigned long)swap_ctx.reads, (unsigned long)swap_ctx.writes,
           (unsigned long)swap_ctx.io_errors,
           (unsigned long)smmu_free_frames (), (unsigned)NFRAMES);
  aprintf ("RESULT: %s\n", pass ? "PASS" : "FAIL");
  app_exit (pass ? 0 : 1);
}
