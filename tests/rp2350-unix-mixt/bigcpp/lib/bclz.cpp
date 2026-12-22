/*
 * bclz.cpp - bclz-<isa>.lib: an LZ77 compressor with hash chains (4 KB
 * window, matches of 3 to 258 bytes) and its decompressor.
 *
 * Format: groups of 8 items led by a flag byte (bit i set: item i is a
 * match). A literal is 1 byte; a match is 2 bytes: 12-bit distance - 1,
 * 4-bit length - 3, and when that 4-bit field is 15, one more byte adds to
 * the length.
 */
#include "../bc.h"

namespace
{
constexpr unsigned kWin = 4096, kHashBits = 12, kMinMatch = 3, kMaxMatch = 15 + 3 + 255;
constexpr unsigned kChain = 32; /* candidates tried per position */

class Matcher
{
public:
  Matcher () : head_ (new int32_t[1u << kHashBits]), prev_ (new int32_t[kWin])
  {
    for (unsigned i = 0; i < (1u << kHashBits); ++i)
      head_[i] = -1;
  }
  ~Matcher ()
  {
    delete[] head_;
    delete[] prev_;
  }
  void insert (const uint8_t* in, size_t i)
  {
    const unsigned h = hash (in + i);
    prev_[i % kWin]  = head_[h];
    head_[h]         = int32_t (i);
  }
  unsigned longest (const uint8_t* in, size_t i, size_t n, unsigned* dist) const
  {
    unsigned best = 0;
    int32_t  c    = head_[hash (in + i)];
    for (unsigned k = 0; k < kChain && c >= 0 && i - size_t (c) <= kWin; ++k)
      {
        const size_t   max = (n - i) < kMaxMatch ? n - i : kMaxMatch;
        unsigned       len = 0;
        const uint8_t* a   = in + c;
        const uint8_t* b   = in + i;
        while (len < max && a[len] == b[len])
          len++;
        if (len > best)
          {
            best  = len;
            *dist = unsigned (i - size_t (c));
            if (len == max)
              break;
          }
        const int32_t p = prev_[size_t (c) % kWin];
        if (p >= c)
          break; /* overwritten slot: older than the window */
        c = p;
      }
    return best;
  }

private:
  static unsigned hash (const uint8_t* p)
  {
    return ((uint32_t (p[0]) << 16 | uint32_t (p[1]) << 8 | p[2]) * 2654435761u) >> (32 - kHashBits);
  }
  int32_t* head_;
  int32_t* prev_;
};
} // namespace

namespace bc
{
size_t
lz_compress (const uint8_t* in, size_t n, uint8_t* out)
{
  Matcher  m;
  size_t   o = 0, i = 0;
  size_t   flag_at = 0;
  unsigned nitem   = 8;
  while (i < n)
    {
      if (nitem == 8)
        {
          flag_at  = o++;
          out[flag_at] = 0;
          nitem    = 0;
        }
      unsigned dist = 0;
      unsigned len  = (i + kMinMatch <= n) ? m.longest (in, i, n, &dist) : 0;
      if (len >= kMinMatch)
        {
          out[flag_at] |= uint8_t (1u << nitem);
          const unsigned l = len - kMinMatch;
          out[o++]         = uint8_t ((dist - 1) >> 4);
          out[o++]         = uint8_t (((dist - 1) & 15u) << 4 | (l < 15 ? l : 15));
          if (l >= 15)
            out[o++] = uint8_t (l - 15);
          for (unsigned k = 0; k < len; ++k, ++i)
            if (i + kMinMatch <= n)
              m.insert (in, i);
        }
      else
        {
          out[o++] = in[i];
          if (i + kMinMatch <= n)
            m.insert (in, i);
          i++;
        }
      nitem++;
    }
  return o;
}

size_t
lz_decompress (const uint8_t* in, size_t n, uint8_t* out, size_t max)
{
  size_t i = 0, o = 0;
  while (i < n)
    {
      const uint8_t flags = in[i++];
      for (unsigned k = 0; k < 8 && i < n; ++k)
        if (flags & (1u << k))
          {
            if (i + 2 > n)
              return 0;
            const unsigned dist = ((unsigned (in[i]) << 4) | (in[i + 1] >> 4)) + 1;
            unsigned       len  = (in[i + 1] & 15u);
            i += 2;
            if (len == 15)
              {
                if (i >= n)
                  return 0;
                len += in[i++];
              }
            len += kMinMatch;
            if (dist > o || o + len > max)
              return 0;
            for (unsigned c = 0; c < len; ++c, ++o)
              out[o] = out[o - dist];
          }
        else
          {
            if (o >= max)
              return 0;
            out[o++] = in[i++];
          }
    }
  return o;
}
} // namespace bc
