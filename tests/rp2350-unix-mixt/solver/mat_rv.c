/*
 * mat_rv.c - /mat-riscv.elf: 1000x1000 single-precision float linear solver,
 *            Hazard3 RV32IMAC .ELF app (main, libunix).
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
 *   - each sweep copies every row onto the stack with sys_vread
 *     (one call per row), x stays on the stack.
 * Same system as mat-arm.elf, so the two results can be compared.
 *
 * Runs on Core 1 (Hazard3) on the ARM root and natively on the RISC-V root.
 * Prints its progress, so it gets its own mux window.
 * It calls sched_yield() after every row: guest apps share Core 1
 * cooperatively, so this lets other guest apps (e.g. a second mat-riscv.elf)
 * run at the same time.
 */

#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif
#include "mat_common.h"

#define PG       4096u
#define OMEGA    0.8f
#define TOL      1e-5f
#define MAXSWEEP 500u

int
main (void)
{
  float row[MAT_N + 1u];        /* a(i,0..999), b(i): 4,004 B */
  float x[MAT_N];               /* 4,000 B */
  char  s1[20], s2[20];

  printf ("[MAT-RV] 1000x1000 float, SOR omega=0.8, soft-float, cpu=%d\n", sched_getcpu ());

  uint32_t bytes = MAT_N * PG;
  uint8_t* base  = (uint8_t*)mmap (0, bytes, PROT_READ | PROT_WRITE, MAP_ANONYMOUS, -1, 0);
  if ((void*)base == MAP_FAILED)
    {
      printf ("[MAT-RV] mmap failed\n");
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
      sys_vwrite (base + i * PG, row, sizeof (row));
      sched_yield ();
      if ((i % 250u) == 249u)
        printf ("[MAT-RV] build rows %lu / 1000\n", (unsigned long)(i + 1u));
      if (sys_should_stop ())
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
          sys_vread (base + i * PG, row, sizeof (row));
          float r = row[MAT_N];
          for (uint32_t j = 0u; j < MAT_N; ++j)
            r -= row[j] * x[j];
          float d = OMEGA * r / row[i];
          x[i] += d;
          d = mat_fabs (d);
          if (d > dmax)
            dmax = d;
          sched_yield ();
        }
      sweep++;
      mat_sci (s1, 0u, dmax);
      printf ("[MAT-RV] sweep %lu  max|dx|=%s\n", (unsigned long)sweep, s1);
      if (sys_should_stop ())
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
  mat_sci (s1, 0u, x[0]);
  mat_sci (s2, 0u, maxe);
  printf ("[MAT-RV] done: sweeps=%lu x[0]=%s max|x-x_true|=%s  %s\n", (unsigned long)sweep, s1,
          s2, (maxe < 1e-3f) ? "PASS" : "FAIL");
  munmap (base, bytes);
  return (maxe < 1e-3f) ? 0 : -2;

out:
  printf ("[MAT-RV] stopped\n");
  munmap (base, bytes);
  return -3;
}
