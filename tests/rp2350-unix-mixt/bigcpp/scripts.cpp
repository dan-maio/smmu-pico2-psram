/*
 * scripts.cpp - the interpreter part: four scripts, each result compared
 * with the same computation in C++.
 */
#include "bigcpp.h"
#include "containers.h"

namespace
{
const char kFib[] = R"(
fn fib (n) { if (n < 2) { return n; } return fib (n - 1) + fib (n - 2); }
fn main () { return fib (20); }
)";

const char kSieve[] = R"(
fn main () {
  var n = 20000;
  var a = new (n);
  var count = 0;
  var i = 2;
  while (i < n) {
    if (a[i] == 0) {
      count = count + 1;
      var j = i * i;
      while (j < n) { a[j] = 1; j = j + i; }
    }
    i = i + 1;
  }
  return count;
}
)";

/* quicksort of 400 pseudo-random numbers; returns 1 if sorted and the sum
 * is kept, else 0. */
const char kSort[] = R"(
fn qs (a, lo, hi) {
  if (lo >= hi) { return 0; }
  var p = a[(lo + hi) / 2];
  var i = lo;
  var j = hi;
  while (i <= j) {
    while (a[i] < p) { i = i + 1; }
    while (a[j] > p) { j = j - 1; }
    if (i <= j) { var t = a[i]; a[i] = a[j]; a[j] = t; i = i + 1; j = j - 1; }
  }
  qs (a, lo, j);
  qs (a, i, hi);
  return 0;
}
fn main () {
  var n = 400;
  var a = new (n);
  var s = 12345;
  var sum = 0;
  var i = 0;
  while (i < n) { s = (s * 1103 + 12345) % 65536; a[i] = s; sum = sum + s; i = i + 1; }
  qs (a, 0, n - 1);
  var ok = 1;
  var sum2 = a[0];
  i = 1;
  while (i < n) { if (a[i - 1] > a[i]) { ok = 0; } sum2 = sum2 + a[i]; i = i + 1; }
  if (sum2 != sum) { ok = 0; }
  return ok;
}
)";

/* the start below 3000 with the longest Collatz chain */
const char kCollatz[] = R"(
fn steps (n) {
  var k = 0;
  while (n != 1) { if (n % 2 == 0) { n = n / 2; } else { n = 3 * n + 1; } k = k + 1; }
  return k;
}
fn main () {
  var best = 1;
  var most = 0;
  var i = 1;
  while (i < 3000) { var s = steps (i); if (s > most) { most = s; best = i; } i = i + 1; }
  return best;
}
)";

uint32_t
fib (uint32_t n)
{
  return n < 2 ? n : fib (n - 1) + fib (n - 2);
}

uint32_t
sieve (uint32_t n)
{
  Vec<uint8_t> a;
  a.resize (n);
  uint32_t c = 0;
  for (uint32_t i = 2; i < n; ++i)
    if (!a[i])
      {
        c++;
        for (uint32_t j = i * i; j < n; j += i)
          a[j] = 1;
      }
  return c;
}

uint32_t
collatz (uint32_t lim)
{
  uint32_t best = 1, most = 0;
  for (uint32_t i = 1; i < lim; ++i)
    {
      uint32_t n = i, k = 0;
      while (n != 1)
        {
          n = (n % 2 == 0) ? n / 2 : 3 * n + 1;
          k++;
        }
      if (k > most)
        {
          most = k;
          best = i;
        }
    }
  return best;
}
} // namespace

int
part_interp (unsigned* checks)
{
  static const struct
  {
    const char* name;
    const char* src;
  } kScripts[] = { { "script fib (20)", kFib },
                   { "script sieve: primes below 20000", kSieve },
                   { "script quicksort of 400 numbers", kSort },
                   { "script longest Collatz chain below 3000", kCollatz } };
  const uint32_t want[] = { fib (20), sieve (20000), 1u, collatz (3000) };
  int            bad    = 0;
  uint32_t       total  = 0;
  for (unsigned k = 0; k < 4; ++k)
    {
      int32_t  r     = 0;
      uint32_t steps = 0;
      const int rc   = script_run (kScripts[k].src, &r, &steps);
      bad += check (kScripts[k].name, rc == 0 ? uint32_t (r) : 0xFFFFFFFFu, want[k], checks);
      total += steps;
    }
  printf ("  interp: %lu nodes evaluated\n", (unsigned long)total);
  /* a script error is reported, not a crash */
  int32_t  r = 0;
  uint32_t s = 0;
  bad += check ("script error: an index out of range is caught",
                uint32_t (script_run ("fn main () { var a = new (3); return a[5]; }", &r, &s)),
                uint32_t (-2), checks);
  bad += check ("script error: a syntax error is caught",
                uint32_t (script_run ("fn main () { return 1 +; }", &r, &s)), uint32_t (-1), checks);
  return bad;
}
