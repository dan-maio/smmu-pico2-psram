/*
 * mat_common.h - Shared pieces of the two 1000x1000 float solver apps
 *                (mat-arm.elf and mat-riscv.elf).
 *
 * Both apps solve the same system A x = b:
 *   - off-diagonal a(r,c) = pseudo-random value in [-5, +5] (a hash of r, c);
 *   - diagonal a(r,r)     = sum of |a(r,c)| over c != r, plus 5
 *                           (strictly diagonally dominant, so both the block
 *                           LU without cross-block pivoting and the SOR
 *                           iteration are stable);
 *   - known answer x_true(i) = 1 + 0.01 * ((i mod 200) - 100);
 *   - b = A x_true, so each app checks max |x - x_true| at the end.
 *
 * Same generator as the 300x300 solver of tests/rp2350-smp-demo (Stage 6).
 * Include unix.h (libunix) first. On RISC-V the float arithmetic is done
 * by the libgcc soft-float routines (Hazard3 has no FPU).
 */

#ifndef MAT_COMMON_H
#define MAT_COMMON_H

#ifndef __linux__
#include "../../rp2350-unix-lite/unix_abi.h"
#else
#include <stdint.h>
#endif

#define MAT_N 1000u

static inline float
mat_offdiag (uint32_t r, uint32_t c)
{
  uint32_t h = (r * 2654435761u) ^ (c * 2246822519u) ^ 0x9E3779B9u;
  h ^= h >> 16;
  h *= 0x85EBCA6Bu;
  h ^= h >> 13;
  return -5.0f + (10.0f / 65535.0f) * (float)(int32_t)(h & 0xFFFFu);
}

static inline float
mat_xtrue (uint32_t i)
{
  return 1.0f + 0.01f * (float)((int32_t)(i % 200u) - 100);
}

static inline float
mat_fabs (float v)
{
  return (v < 0.0f) ? -v : v;
}

/* ---- tiny text helpers (no libc) ---------------------------------------- */

__attribute__ ((unused)) static unsigned
mat_cat (char* d, unsigned p, const char* s)
{
  while (*s)
    d[p++] = *s++;
  d[p] = '\0';
  return p;
}

__attribute__ ((unused)) static unsigned
mat_u32 (char* d, unsigned p, uint32_t v)
{
  char     t[12];
  unsigned n = 0u;
  do
    {
      t[n++] = (char)('0' + (v % 10u));
      v /= 10u;
    }
  while (v != 0u);
  while (n > 0u)
    d[p++] = t[--n];
  d[p] = '\0';
  return p;
}

/* v as "-1.234e-05". */
__attribute__ ((unused)) static unsigned
mat_sci (char* d, unsigned p, float v)
{
  if (v < 0.0f)
    {
      d[p++] = '-';
      v      = -v;
    }
  int exp = 0;
  if (v != 0.0f)
    {
      for (unsigned g = 0u; v >= 10.0f && g < 45u; ++g)
        {
          v /= 10.0f;
          exp++;
        }
      for (unsigned g = 0u; v < 1.0f && g < 45u; ++g)
        {
          v *= 10.0f;
          exp--;
        }
    }
  uint32_t s = (uint32_t)(v * 1000.0f + 0.5f);
  if (s >= 10000u)
    {
      s /= 10u;
      exp++;
    }
  d[p++] = (char)('0' + s / 1000u);
  d[p++] = '.';
  d[p++] = (char)('0' + (s / 100u) % 10u);
  d[p++] = (char)('0' + (s / 10u) % 10u);
  d[p++] = (char)('0' + s % 10u);
  d[p++] = 'e';
  d[p++] = (exp < 0) ? '-' : '+';
  uint32_t e = (uint32_t)((exp < 0) ? -exp : exp);
  d[p++] = (char)('0' + e / 10u);
  d[p++] = (char)('0' + e % 10u);
  d[p]   = '\0';
  return p;
}

#endif /* MAT_COMMON_H */
