/*
 * mat_arm.c - /mat-arm.elf: 1000x1000 single-precision float linear solver,
 *             Cortex-M33 .ELF app (main, libunix), hardware FPU (FPv5-SP).
 *
 * Method: blocked Gaussian elimination (block LU), the same algorithm as the
 * 300x300 solver of tests/rp2350-smp-demo (Stage 6), scaled to 1000x1000:
 *   - the matrix is 40 x 40 tiles of 25 x 25 floats (2,500 B each), one tile
 *     per 4 KB virtual page: 6.4 MB of tlb-smmu virtual memory, far bigger
 *     than the 128 KB SRAM frame pool, so it pages to the SD card;
 *   - each tile is copied into a buffer on the app's stack with sys_vread,
 *     worked on at full FPU speed, and written back with sys_vwrite;
 *   - step k: factor the diagonal tile, M = A(i,k) * A(k,k)^-1 for every
 *     tile below it, then A(i,j) -= M * A(k,j) and b(i) -= M * b(k);
 *   - block back-substitution, then max |x - x_true| is checked.
 *
 * Runs natively on the ARM root and on Core 1 (Cortex-M33) on the RISC-V
 * root. Prints its progress, so it gets its own mux window.
 * It calls sched_yield() after every tile: guest apps share Core 1
 * cooperatively, so this lets other guest apps (e.g. a second mat-arm.elf)
 * run at the same time.
 */

#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif
#include "mat_common.h"

#define TB  25u                 /* tile size */
#define NB  (MAT_N / TB)        /* 40 tiles per row */
#define PG  4096u               /* one tile per page */

typedef float tile_t[TB][TB];

/* C -= M * K */
static void
mat_mul_sub (tile_t C, tile_t M, tile_t K)
{
  for (uint32_t i = 0u; i < TB; ++i)
    for (uint32_t k = 0u; k < TB; ++k)
      {
        float m = M[i][k];
        for (uint32_t j = 0u; j < TB; ++j)
          C[i][j] -= m * K[k][j];
      }
}

/* LU (partial pivoting) of A transposed, into LU / ipiv. */
static void
lu_factor_T (tile_t A, tile_t LU, uint8_t* ipiv)
{
  for (uint32_t i = 0u; i < TB; ++i)
    for (uint32_t j = 0u; j < TB; ++j)
      LU[i][j] = A[j][i];
  for (uint32_t k = 0u; k < TB; ++k)
    {
      uint32_t p = k;
      float    m = mat_fabs (LU[k][k]);
      for (uint32_t i = k + 1u; i < TB; ++i)
        {
          float v = mat_fabs (LU[i][k]);
          if (v > m)
            {
              m = v;
              p = i;
            }
        }
      ipiv[k] = (uint8_t)p;
      if (p != k)
        for (uint32_t j = 0u; j < TB; ++j)
          {
            float t  = LU[k][j];
            LU[k][j] = LU[p][j];
            LU[p][j] = t;
          }
      float inv = 1.0f / LU[k][k];
      for (uint32_t i = k + 1u; i < TB; ++i)
        {
          float f  = LU[i][k] * inv;
          LU[i][k] = f;
          for (uint32_t j = k + 1u; j < TB; ++j)
            LU[i][j] -= f * LU[k][j];
        }
    }
}

/* In place, every row r of X becomes X[r] * A^-1 (A factored by lu_factor_T). */
static void
solve_rows_T (tile_t X, tile_t LU, const uint8_t* ipiv)
{
  float y[TB];
  for (uint32_t r = 0u; r < TB; ++r)
    {
      for (uint32_t i = 0u; i < TB; ++i)
        y[i] = X[r][i];
      for (uint32_t k = 0u; k < TB; ++k)
        {
          uint32_t p = ipiv[k];
          if (p != k)
            {
              float t = y[k];
              y[k]    = y[p];
              y[p]    = t;
            }
        }
      for (uint32_t i = 1u; i < TB; ++i)
        {
          float s = y[i];
          for (uint32_t j = 0u; j < i; ++j)
            s -= LU[i][j] * y[j];
          y[i] = s;
        }
      for (int i = (int)TB - 1; i >= 0; --i)
        {
          float s = y[i];
          for (uint32_t j = (uint32_t)i + 1u; j < TB; ++j)
            s -= LU[i][j] * y[j];
          y[i] = s / LU[i][i];
        }
      for (uint32_t i = 0u; i < TB; ++i)
        X[r][i] = y[i];
    }
}

/* Solve A out = rhs (A destroyed: Gaussian elimination, partial pivoting). */
static void
lu_solve_vec (tile_t A, float* rhs, float* out)
{
  for (uint32_t i = 0u; i < TB; ++i)
    out[i] = rhs[i];
  for (uint32_t k = 0u; k < TB; ++k)
    {
      uint32_t p = k;
      float    m = mat_fabs (A[k][k]);
      for (uint32_t i = k + 1u; i < TB; ++i)
        {
          float v = mat_fabs (A[i][k]);
          if (v > m)
            {
              m = v;
              p = i;
            }
        }
      if (p != k)
        {
          for (uint32_t j = 0u; j < TB; ++j)
            {
              float t = A[k][j];
              A[k][j] = A[p][j];
              A[p][j] = t;
            }
          float t = out[k];
          out[k]  = out[p];
          out[p]  = t;
        }
      float inv = 1.0f / A[k][k];
      for (uint32_t i = k + 1u; i < TB; ++i)
        {
          float f = A[i][k] * inv;
          for (uint32_t j = k + 1u; j < TB; ++j)
            A[i][j] -= f * A[k][j];
          out[i] -= f * out[k];
        }
    }
  for (int i = (int)TB - 1; i >= 0; --i)
    {
      float s = out[i];
      for (uint32_t j = (uint32_t)i + 1u; j < TB; ++j)
        s -= A[i][j] * out[j];
      out[i] = s / A[i][i];
    }
}

int
main (void)
{
  tile_t  LU, M, K, C;          /* 4 x 2,500 B on the 16 KB stack */
  uint8_t ipiv[TB];
  float   bk[TB], bi[TB];

  printf ("[MAT-ARM] 1000x1000 float, block LU 40x40 tiles of 25x25, hw FPU, cpu=%d\n",
          sched_getcpu ());

  /* Tiles, then one page for b, one for x. */
  uint32_t bytes = (NB * NB + 2u) * PG;
  uint8_t* base  = (uint8_t*)mmap (0, bytes, PROT_READ | PROT_WRITE,
                                   MAP_ANONYMOUS, -1, 0);
  if ((void*)base == MAP_FAILED)
    {
      printf ("[MAT-ARM] mmap failed\n");
      return -1;
    }
#define TILE(r, c) (base + ((r) * NB + (c)) * PG)
  float* vb = (float*)(base + NB * NB * PG);
  float* vx = (float*)(base + (NB * NB + 1u) * PG);

  /* ---- build A and b = A x_true ---- */
  for (uint32_t br = 0u; br < NB; ++br)
    {
      float rsum[TB];
      for (uint32_t r = 0u; r < TB; ++r)
        {
          rsum[r] = 0.0f;
          bi[r]   = 0.0f;
        }
      for (uint32_t bc = 0u; bc < NB; ++bc)
        {
          if (bc == br)
            continue;
          for (uint32_t r = 0u; r < TB; ++r)
            for (uint32_t c = 0u; c < TB; ++c)
              {
                float v = mat_offdiag (br * TB + r, bc * TB + c);
                C[r][c] = v;
                rsum[r] += mat_fabs (v);
                bi[r] += v * mat_xtrue (bc * TB + c);
              }
          sys_vwrite (TILE (br, bc), C, sizeof (tile_t));
          sched_yield ();
        }
      for (uint32_t r = 0u; r < TB; ++r)
        {
          for (uint32_t c = 0u; c < TB; ++c)
            {
              if (r == c)
                continue;
              float v = mat_offdiag (br * TB + r, br * TB + c);
              C[r][c] = v;
              rsum[r] += mat_fabs (v);
              bi[r] += v * mat_xtrue (br * TB + c);
            }
          float d = rsum[r] + 5.0f;
          C[r][r] = d;
          bi[r] += d * mat_xtrue (br * TB + r);
        }
      sys_vwrite (TILE (br, br), C, sizeof (tile_t));
      sys_vwrite (vb + br * TB, bi, sizeof (bi));
      if ((br % 10u) == 9u)
        printf ("[MAT-ARM] build rows %lu / 1000\n", (unsigned long)((br + 1u) * TB));
      if (sys_should_stop ())
        goto out;
    }

  /* ---- block elimination ---- */
  for (uint32_t k = 0u; k + 1u < NB; ++k)
    {
      sys_vread (TILE (k, k), C, sizeof (tile_t));
      lu_factor_T (C, LU, ipiv);
      sys_vread (vb + k * TB, bk, sizeof (bk));
      for (uint32_t i = k + 1u; i < NB; ++i)
        {
          sys_vread (TILE (i, k), M, sizeof (tile_t));
          solve_rows_T (M, LU, ipiv);
          sys_vread (vb + i * TB, bi, sizeof (bi));
          for (uint32_t r = 0u; r < TB; ++r)
            {
              float s = 0.0f;
              for (uint32_t c = 0u; c < TB; ++c)
                s += M[r][c] * bk[c];
              bi[r] -= s;
            }
          sys_vwrite (vb + i * TB, bi, sizeof (bi));
          for (uint32_t j = k + 1u; j < NB; ++j)
            {
              sys_vread (TILE (k, j), K, sizeof (tile_t));
              sys_vread (TILE (i, j), C, sizeof (tile_t));
              mat_mul_sub (C, M, K);
              sys_vwrite (TILE (i, j), C, sizeof (tile_t));
              sched_yield ();
            }
          if (sys_should_stop ())
            goto out;
        }
      printf ("[MAT-ARM] eliminate step %lu / %lu\n", (unsigned long)(k + 1u),
              (unsigned long)(NB - 1u));
    }

  /* ---- block back-substitution ---- */
  for (int ib = (int)NB - 1; ib >= 0; --ib)
    {
      uint32_t bi_ = (uint32_t)ib;
      float    rhs[TB];
      sys_vread (vb + bi_ * TB, rhs, sizeof (rhs));
      for (uint32_t jb = bi_ + 1u; jb < NB; ++jb)
        {
          sys_vread (TILE (bi_, jb), C, sizeof (tile_t));
          sys_vread (vx + jb * TB, bk, sizeof (bk));
          for (uint32_t r = 0u; r < TB; ++r)
            for (uint32_t c = 0u; c < TB; ++c)
              rhs[r] -= C[r][c] * bk[c];
        }
      sys_vread (TILE (bi_, bi_), C, sizeof (tile_t));
      lu_solve_vec (C, rhs, bi);
      sys_vwrite (vx + bi_ * TB, bi, sizeof (bi));
      sched_yield ();
      if (sys_should_stop ())
        goto out;
    }

  /* ---- check ---- */
  float maxe = 0.0f;
  for (uint32_t b = 0u; b < NB; ++b)
    {
      sys_vread (vx + b * TB, bk, sizeof (bk));
      for (uint32_t r = 0u; r < TB; ++r)
        {
          float e = mat_fabs (bk[r] - mat_xtrue (b * TB + r));
          if (e > maxe)
            maxe = e;
        }
    }
  {
    char     m[96];
    sys_vread (vx, bk, sizeof (bk));
    unsigned p = mat_cat (m, 0u, "[MAT-ARM] done: x[0]=");
    p          = mat_sci (m, p, bk[0]);
    p          = mat_cat (m, p, " max|x-x_true|=");
    p          = mat_sci (m, p, maxe);
    p          = mat_cat (m, p, (maxe < 1e-3f) ? "  PASS\n" : "  FAIL\n");
    printf ("%s", m);
  }
  munmap (base, bytes);
  return (maxe < 1e-3f) ? 0 : -2;

out:
  printf ("[MAT-ARM] stopped\n");
  munmap (base, bytes);
  return -3;
#undef TILE
}
