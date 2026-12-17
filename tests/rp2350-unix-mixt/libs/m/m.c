/*
 * m.c - m-arm.lib / m-riscv.lib: the math functions libraries import,
 * from the toolchain's libm (newlib), for apps that the OS cannot give
 * them to: a guest app (the other ISA, on Core 1) and its libraries. A
 * native app gets them from the OS first, so it does not load this one.
 *
 * The Makefile links sinf, cosf, logf, sqrtf and log in (-u). libm sets
 * errno: here a word of the library's own, not shared with the app.
 */
static int s_errno;

int*
__errno (void)
{
  return &s_errno;
}
