/*
 * oper.cpp - OPER: the smallest example app, in C++. Two template
 *            functions, add() and prod(), used for int and for float.
 *            One source, two .ELF apps:
 *
 *     oper-arm.elf     ARM Cortex-M33: floats on the FPU (hard float)
 *     oper-riscv.elf  Hazard3 RISC-V: no FPU, floats in libgcc (soft float)
 */
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

#ifdef __riscv
#define TAG "[OPER-RV] "
#else
#define TAG "[OPER] "
#endif

template <typename T>
T
add (T a, T b)
{
  return a + b;
}

template <typename T>
T
prod (T a, T b)
{
  return a * b;
}

int
main ()
{
  // volatile: computed on the board, not by the compiler at build time.
  volatile int   i1 = 3, i2 = 4;
  volatile float f1 = 1.5f, f2 = 2.25f;

  int   is = add (i1, i2);   // add<int>
  int   ip = prod (i1, i2);  // prod<int>
  float fs = add (f1, f2);   // add<float>:  ARM vadd.f32, RISC-V __addsf3
  float fp = prod (f1, f2);  // prod<float>: ARM vmul.f32, RISC-V __mulsf3

  printf (TAG "add<int>(3, 4)          = %d\n", is);
  printf (TAG "prod<int>(3, 4)         = %d\n", ip);
  printf (TAG "add<float>(1.5, 2.25)   = %.3f\n", fs);
  printf (TAG "prod<float>(1.5, 2.25)  = %.3f\n", fp);

  return (is == 7 && ip == 12 && fs == 3.75f && fp == 3.375f) ? 0 : -1;
}
