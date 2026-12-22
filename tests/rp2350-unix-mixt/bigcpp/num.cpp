/*
 * num.cpp - the numeric part, through the shared library bcmath: a
 * 1,024-point FFT (impulse, round trip, Parseval) and 20 linear systems
 * of 40 equations (LU), float.
 */
#include "bc.h"
#include "bigcpp.h"
#include "containers.h"

namespace
{
float
fabs_ (float v)
{
  return v < 0 ? -v : v;
}
float
frand (Rng& r)
{
  return float (r.next () % 20001u) / 10000.0f - 1.0f; /* -1 .. 1 */
}
} // namespace

int
part_num (unsigned* checks)
{
  int            bad = 0;
  constexpr unsigned kN = 1024;
  bc::Cplx*      x   = new bc::Cplx[kN];
  bc::Cplx*      y   = new bc::Cplx[kN];
  Rng            rng (99);

  /* impulse: every bin is 1 */
  for (unsigned i = 0; i < kN; ++i)
    x[i] = bc::Cplx{ i == 0 ? 1.0f : 0.0f, 0.0f };
  bc::fft (x, kN, false);
  float e = 0;
  for (unsigned i = 0; i < kN; ++i)
    {
      const float d = fabs_ (x[i].re - 1.0f) + fabs_ (x[i].im);
      e             = d > e ? d : e;
    }
  bad += check ("bcmath: FFT of an impulse is flat (error < 1e-5)", e < 1e-5f, 1, checks);

  /* noise: round trip and Parseval */
  float ex = 0, ef = 0;
  for (unsigned i = 0; i < kN; ++i)
    {
      x[i] = y[i] = bc::Cplx{ frand (rng), frand (rng) };
      ex += x[i].re * x[i].re + x[i].im * x[i].im;
    }
  bc::fft (x, kN, false);
  for (unsigned i = 0; i < kN; ++i)
    ef += x[i].re * x[i].re + x[i].im * x[i].im;
  bc::fft (x, kN, true);
  e = 0;
  for (unsigned i = 0; i < kN; ++i)
    {
      const float d = fabs_ (x[i].re - y[i].re) + fabs_ (x[i].im - y[i].im);
      e             = d > e ? d : e;
    }
  bad += check ("bcmath: FFT then inverse FFT gives the signal back (error < 1e-4)", e < 1e-4f, 1, checks);
  bad += check ("bcmath: Parseval: energy kept (relative error < 1e-4)",
                fabs_ (ef / float (kN) - ex) < 1e-4f * ex, 1, checks);
  delete[] y;
  delete[] x;

  /* linear systems: A diagonally dominant, b = A x_true */
  constexpr unsigned kM = 40, kSys = 20;
  float*             a = new float[kM * kM];
  float*             b = new float[kM];
  float*             t = new float[kM];
  float              worst = 0;
  unsigned           fails = 0;
  for (unsigned s = 0; s < kSys; ++s)
    {
      for (unsigned i = 0; i < kM; ++i)
        {
          t[i] = frand (rng);
          for (unsigned j = 0; j < kM; ++j)
            a[i * kM + j] = frand (rng) + (i == j ? float (kM) : 0.0f);
        }
      for (unsigned i = 0; i < kM; ++i)
        {
          float v = 0;
          for (unsigned j = 0; j < kM; ++j)
            v += a[i * kM + j] * t[j];
          b[i] = v;
        }
      if (!bc::lu_solve (a, b, kM))
        fails++;
      for (unsigned i = 0; i < kM; ++i)
        {
          const float d = fabs_ (b[i] - t[i]);
          worst         = d > worst ? d : worst;
        }
    }
  bad += check ("bcmath: 20 systems of 40 equations solved (LU)", fails, 0, checks);
  bad += check ("bcmath: solutions within 1e-4 of the true ones", worst < 1e-4f, 1, checks);
  delete[] t;
  delete[] b;
  delete[] a;
  return bad;
}
