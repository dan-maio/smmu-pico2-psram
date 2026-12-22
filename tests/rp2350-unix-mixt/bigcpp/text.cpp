/*
 * text.cpp - the text part: 256 KB of generated text in VMEM (8 KB
 * chunks), a word count in a hash map, SHA-256 and LZ compression
 * through the shared libraries bcsha and bclz, then decompression and the
 * digest again.
 */
#include "bc.h"
#include "bigcpp.h"
#include "containers.h"

namespace
{
const char* const kWords[] = {
  "the",     "of",      "and",    "flash",  "memory", "code",   "data",   "page",
  "virtual", "address", "table",  "cache",  "swap",   "card",   "core",   "thread",
  "kernel",  "library", "linker", "symbol", "stack",  "heap",   "block",  "sector",
  "erase",   "program", "read",   "write",  "fault",  "trap",   "frame",  "window",
  "process", "slot",    "guest",  "host",   "build",  "test",   "check",  "bench",
  "number",  "result",  "error",  "value",  "string", "array",  "record", "key",
  "sort",    "merge",   "hash",   "chain",  "match",  "token",  "parse",  "node",
  "float",   "matrix",  "vector", "signal", "filter", "sample", "rate",   "time"
};
constexpr unsigned kNWords = sizeof kWords / sizeof kWords[0];
constexpr uint32_t kChunk = 8192, kChunks = 32; /* 256 KB */

/* a word index, small ones much more often (roughly Zipf) */
unsigned
pick (Rng& r)
{
  const uint32_t a = r.next () % kNWords, b = r.next () % kNWords;
  return a < b ? a : b;
}
} // namespace

int
part_text (unsigned* checks)
{
  int bad = 0;

  /* the libraries' known answers */
  {
    bc::Sha256 h;
    h.update ("abc", 3);
    uint8_t d[32];
    h.final (d);
    bad += check ("bcsha: SHA-256 (\"abc\") = ba7816bf...f20015ad",
                  (uint32_t (d[0]) << 24 | uint32_t (d[1]) << 16 | uint32_t (d[2]) << 8 | d[3])
                      ^ (uint32_t (d[28]) << 24 | uint32_t (d[29]) << 16 | uint32_t (d[30]) << 8 | d[31]),
                  0xba7816bfu ^ 0xf20015adu, checks);
    bad += check ("bcsha: CRC-32 (\"123456789\")", bc::crc32 ("123456789", 9), 0xCBF43926u, checks);
  }

  uint8_t* text = static_cast<uint8_t*> (sys_vmalloc (kChunks * kChunk));
  uint8_t* pack = static_cast<uint8_t*> (sys_vmalloc (kChunks * (kChunk + kChunk / 8 + 16)));
  if (!check ("VMEM: text and packed areas allocated", text && pack, 1, checks))
    {
      uint8_t*      buf = new uint8_t[kChunk + 32];
      uint8_t*      lz  = new uint8_t[kChunk + kChunk / 8 + 16];
      Vec<uint32_t> want;
      want.resize (kNWords);
      Rng        rng (7);
      bc::Sha256 h1;

      /* generate: whole words, a chunk ends where the next word would not fit */
      Vec<uint32_t> len;
      for (uint32_t c = 0; c < kChunks; ++c)
        {
          uint32_t n = 0, col = 0;
          for (;;)
            {
              const unsigned w  = pick (rng);
              const uint32_t wl = uint32_t (strlen (kWords[w]));
              if (n + wl + 1 > kChunk)
                break;
              memcpy (buf + n, kWords[w], wl);
              n += wl;
              buf[n++] = (++col % 12 == 0) ? '\n' : ' ';
              want[w]++;
            }
          len.push (n);
          h1.update (buf, n);
          sys_vwrite (text + c * kChunk, buf, n);
        }
      uint8_t d1[32];
      h1.final (d1);

      /* count words, compress */
      HashMap<Str, uint32_t> count;
      uint32_t               packed = 0, total = 0;
      Vec<uint32_t>          plen;
      for (uint32_t c = 0; c < kChunks; ++c)
        {
          sys_vread (text + c * kChunk, buf, len[c]);
          uint32_t b = 0;
          for (uint32_t i = 0; i < len[c]; ++i)
            if (buf[i] == ' ' || buf[i] == '\n')
              {
                count[Str (reinterpret_cast<const char*> (buf + b), i - b)]++;
                b = i + 1;
              }
          const size_t m = bc::lz_compress (buf, len[c], lz);
          sys_vwrite (pack + c * (kChunk + kChunk / 8 + 16), lz, uint32_t (m));
          plen.push (uint32_t (m));
          packed += uint32_t (m);
          total += len[c];
        }
      uint32_t wrong = count.size () == kNWords ? 0 : 1;
      for (unsigned w = 0; w < kNWords; ++w)
        {
          const uint32_t* v = count.find (Str (kWords[w], strlen (kWords[w])));
          if (v == nullptr || *v != want[w])
            wrong++;
        }
      bad += check ("text: word counts in a hash map = the generator's", wrong, 0, checks);
      printf ("  text: %lu bytes packed to %lu (%lu%%)\n", (unsigned long)total, (unsigned long)packed,
              (unsigned long)(packed * 100u / total));
      bad += check ("bclz: the text packs to less than half", packed * 2u < total, 1, checks);

      /* decompress, digest again */
      bc::Sha256 h2;
      uint32_t   badlen = 0;
      for (uint32_t c = 0; c < kChunks; ++c)
        {
          sys_vread (pack + c * (kChunk + kChunk / 8 + 16), lz, plen[c]);
          const size_t n = bc::lz_decompress (lz, plen[c], buf, kChunk);
          if (n != len[c])
            badlen++;
          h2.update (buf, n);
        }
      uint8_t d2[32];
      h2.final (d2);
      bad += check ("bclz: every chunk unpacks to its size", badlen, 0, checks);
      bad += check ("bclz + bcsha: the unpacked text has the same SHA-256", memcmp (d1, d2, 32) == 0, 1,
                    checks);
      delete[] lz;
      delete[] buf;
    }
  else
    bad++;
  if (pack)
    sys_vfree (pack);
  if (text)
    sys_vfree (text);
  return bad;
}
