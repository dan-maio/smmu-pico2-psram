/*
 * mat_rv.c - /MAT-RV.BIN: 1000x1000 single-precision float linear solver,
 *            Hazard3 RV32IMAC PIC app.
 *
 * Hazard3 has no FPU: the float arithmetic is done by the libgcc soft-float
 * routines, linked into the app (that is why it is bigger than 4 KB).
 *
 * Method: iterative, successive under-relaxation (SOR with omega = 0.8):
 *     x(i) <- x(i) + omega * (b(i) - sum_j a(i,j) x(j)) / a(i,i)
 * row by row, using the newest x values, until no x(i) changes by more
 * than 1e-5 (at most 500 sweeps).
 *   - row i lives in its own 4 KB virtual page: 1000 floats, then b(i) at
 *     float 1000. 1000 pages = 4 MB of tlb-smmu virtual memory, paged to SD;
 *   - each sweep copies every row onto the stack with sys->vread
 *     (one call per row), x stays on the stack.
 * Same system as MAT-ARM.BIN, so the two results can be compared.
 *
 * Runs on Core 1 (Hazard3) on the ARM root and natively on the RISC-V root.
 * Prints its progress, so it gets its own mux window.
 * It calls sys->yield() after every row: guest apps share Core 1
 * cooperatively, so this lets other guest apps (e.g. a second MAT-RV.BIN)
 * run at the same time.
 */

#include "mat_common.h"
#include "../../rp2350-unix-lite/rv_sup/rv_bridge.h" /* URV3_MAGIC */

#define PG       4096u
#define OMEGA    0.8f
#define TOL      1e-5f
#define MAXSWEEP 500u

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  URV3_MAGIC,
  16u,
  0u,
  0u
};

static void
say (const unix_api_t* sys, const char* a, uint32_t n, const char* b,
     float f, const char* c)
{
  char     m[96];
  unsigned p = mat_cat (m, 0u, "[MAT-RV] ");
  p          = mat_cat (m, p, a);
  if (b)
    {
      p = mat_u32 (m, p, n);
      p = mat_cat (m, p, b);
      if (c)
        {
          p = mat_sci (m, p, f);
          p = mat_cat (m, p, c);
        }
    }
  p = mat_cat (m, p, "\n");
  sys->puts (m);
}

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  (void)arg;
  float row[MAT_N + 1u];        /* a(i,0..999), b(i): 4,004 B */
  float x[MAT_N];               /* 4,000 B */

  say (sys, "1000x1000 float, SOR omega=0.8, soft-float, cpu=",
       sys->getcpu (), "", 0.0f, 0);

  uint32_t bytes = MAT_N * PG;
  uint8_t* base  = (uint8_t*)sys->mmap (0, bytes, U_PROT_RW, U_MAP_ANON);
  if ((void*)base == U_MAP_FAILED)
    {
      say (sys, "mmap failed", 0u, 0, 0.0f, 0);
      return -1;
    }

  /* ---- build A and b = A x_true, one row per page ---- */
  for (uint32_t i = 0u; i < MAT_N; ++i)
    {
      float rsum = 0.0f, b = 0.0f;
      for (uint32_t j = 0u; j < MAT_N; ++j)
        {
          if (j == i)
            continue;
          float v = mat_offdiag (i, j);
          row[j]  = v;
          rsum += mat_fabs (v);
          b += v * mat_xtrue (j);
        }
      row[i] = rsum + 5.0f;
      b += row[i] * mat_xtrue (i);
      row[MAT_N] = b;
      sys->vwrite (base + i * PG, row, sizeof (row));
      sys->yield ();
      if ((i % 250u) == 249u)
        say (sys, "build rows ", i + 1u, " / 1000", 0.0f, 0);
      if (sys->should_stop ())
        goto out;
    }

  /* ---- SOR sweeps ---- */
  for (uint32_t j = 0u; j < MAT_N; ++j)
    x[j] = 0.0f;
  uint32_t sweep = 0u;
  float    dmax  = 1.0f;
  while (dmax > TOL && sweep < MAXSWEEP)
    {
      dmax = 0.0f;
      for (uint32_t i = 0u; i < MAT_N; ++i)
        {
          sys->vread (base + i * PG, row, sizeof (row));
          float r = row[MAT_N];
          for (uint32_t j = 0u; j < MAT_N; ++j)
            r -= row[j] * x[j];
          float d = OMEGA * r / row[i];
          x[i] += d;
          d = mat_fabs (d);
          if (d > dmax)
            dmax = d;
          sys->yield ();
        }
      sweep++;
      say (sys, "sweep ", sweep, "  max|dx|=", dmax, "");
      if (sys->should_stop ())
        goto out;
    }

  /* ---- check ---- */
  float maxe = 0.0f;
  for (uint32_t i = 0u; i < MAT_N; ++i)
    {
      float e = mat_fabs (x[i] - mat_xtrue (i));
      if (e > maxe)
        maxe = e;
    }
  {
    char     m[96];
    unsigned p = mat_cat (m, 0u, "[MAT-RV] done: sweeps=");
    p          = mat_u32 (m, p, sweep);
    p          = mat_cat (m, p, " x[0]=");
    p          = mat_sci (m, p, x[0]);
    p          = mat_cat (m, p, " max|x-x_true|=");
    p          = mat_sci (m, p, maxe);
    p          = mat_cat (m, p, (maxe < 1e-3f) ? "  PASS\n" : "  FAIL\n");
    sys->puts (m);
  }
  sys->munmap (base, bytes);
  return (maxe < 1e-3f) ? 0 : -2;

out:
  say (sys, "stopped", 0u, 0, 0.0f, 0);
  sys->munmap (base, bytes);
  return -3;
}
