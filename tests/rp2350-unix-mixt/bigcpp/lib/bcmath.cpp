/*
 * bcmath.cpp - bcmath-<isa>.lib: an iterative radix-2 complex FFT and a
 * linear solver (LU with partial pivoting). float only: hardware FPU on
 * ARM, libgcc soft-float on RISC-V. sinf/cosf are not used (the twiddles
 * come from a recurrence), so the library needs no libm.
 */
#include "../bc.h"

namespace
{
inline float
fabs_ (float v)
{
  return v < 0 ? -v : v;
}

/* cos and sin of 2*pi/m by repeated half-angle steps from cos(pi) = -1. */
void
unit_root (unsigned m, float* c, float* s)
{
  double cc = -1.0, ss = 0.0; /* angle pi: m = 2 */
  for (unsigned k = 2; k < m; k *= 2)
    {
      /* half angle: cos = sqrt((1+c)/2), sin = s / (2 cos) */
      double x = (1.0 + cc) / 2.0, r = x > 0 ? x : 0;
      double g = r > 1 ? r : 1; /* Newton square root */
      for (int it = 0; it < 40; ++it)
        g = 0.5 * (g + r / g);
      cc = g;
      ss = ss / (2.0 * g);
      if (k == 2)
        ss = 1.0; /* pi/2 */
    }
  *c = float (cc);
  *s = float (ss);
}
} // namespace

namespace bc
{
void
fft (Cplx* x, unsigned n, bool inverse)
{
  for (unsigned i = 1, j = 0; i < n; ++i)
    {
      unsigned bit = n >> 1;
      for (; j & bit; bit >>= 1)
        j ^= bit;
      j ^= bit;
      if (i < j)
        {
          const Cplx t = x[i];
          x[i]         = x[j];
          x[j]         = t;
        }
    }
  for (unsigned m = 2; m <= n; m *= 2)
    {
      float wc, ws;
      unit_root (m, &wc, &ws);
      if (!inverse)
        ws = -ws;
      for (unsigned k = 0; k < n; k += m)
        {
          float cr = 1, ci = 0;
          for (unsigned j = 0; j < m / 2; ++j)
            {
              Cplx&       a  = x[k + j];
              Cplx&       b  = x[k + j + m / 2];
              const float tr = b.re * cr - b.im * ci, ti = b.re * ci + b.im * cr;
              b.re           = a.re - tr;
              b.im           = a.im - ti;
              a.re += tr;
              a.im += ti;
              const float nr = cr * wc - ci * ws;
              ci             = cr * ws + ci * wc;
              cr             = nr;
            }
        }
    }
  if (inverse)
    for (unsigned i = 0; i < n; ++i)
      {
        x[i].re /= float (n);
        x[i].im /= float (n);
      }
}

bool
lu_solve (float* a, float* b, unsigned n)
{
  for (unsigned c = 0; c < n; ++c)
    {
      unsigned p = c;
      for (unsigned r = c + 1; r < n; ++r)
        if (fabs_ (a[r * n + c]) > fabs_ (a[p * n + c]))
          p = r;
      if (fabs_ (a[p * n + c]) < 1e-12f)
        return false;
      if (p != c)
        {
          for (unsigned k = 0; k < n; ++k)
            {
              const float t = a[c * n + k];
              a[c * n + k]  = a[p * n + k];
              a[p * n + k]  = t;
            }
          const float t = b[c];
          b[c]          = b[p];
          b[p]          = t;
        }
      for (unsigned r = c + 1; r < n; ++r)
        {
          const float f = a[r * n + c] / a[c * n + c];
          for (unsigned k = c; k < n; ++k)
            a[r * n + k] -= f * a[c * n + k];
          b[r] -= f * b[c];
        }
    }
  for (unsigned c = n; c-- > 0;)
    {
      float s = b[c];
      for (unsigned k = c + 1; k < n; ++k)
        s -= a[c * n + k] * b[k];
      b[c] = s / a[c * n + c];
    }
  return true;
}
} // namespace bc
