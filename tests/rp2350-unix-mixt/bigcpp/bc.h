/*
 * bc.h - what the bigcpp app imports from its three shared libraries
 * (bcsha, bclz, bcmath). The libraries are .lib files on the SD card: at
 * exec the OS finds them by these symbols and links them into flash with
 * the app.
 */
#ifndef BIGCPP_BC_H_
#define BIGCPP_BC_H_

#include <stddef.h>
#include <stdint.h>

namespace bc
{
/* bcsha: SHA-256 and CRC-32. */
class Sha256
{
public:
  Sha256 ();
  void update (const void* data, size_t n);
  void final (uint8_t out[32]);

private:
  void     block (const uint8_t* p);
  uint32_t h_[8];
  uint64_t len_;
  uint8_t  buf_[64];
  uint32_t nbuf_;
};
uint32_t crc32 (const void* data, size_t n, uint32_t crc = 0);

/* bclz: LZ77 (hash chains, 4 KB window). compress returns the packed size
 * (at most n + n / 8 + 16 bytes), decompress the unpacked size, or 0. */
size_t lz_compress (const uint8_t* in, size_t n, uint8_t* out);
size_t lz_decompress (const uint8_t* in, size_t n, uint8_t* out, size_t max);

/* bcmath: complex FFT (n a power of two, in place) and a linear solver
 * (LU with partial pivoting; a is n x n, row major; b becomes x). */
struct Cplx
{
  float re, im;
};
void fft (Cplx* x, unsigned n, bool inverse);
bool lu_solve (float* a, float* b, unsigned n);
} // namespace bc

#endif
