/*
 * oper.cpp - OPER: the smallest example app, in C++. Two template
 *            functions, add() and prod(), used for int and for float.
 *
 *     OPER.BIN     ARM Cortex-M33: floats on the FPU (hard float)
 *     OPER-RV.BIN  Hazard3 RISC-V: no FPU, floats in libgcc (soft float)
 */

#include "unix_abi.h"
#ifdef __riscv
#include "rv_bridge.h" // URV3_MAGIC
#define OPER_MAGIC URV3_MAGIC
#define TAG        "[OPER-RV] "
#else
#define OPER_MAGIC UPIC_MAGIC
#define TAG        "[OPER] "
#endif

// The header: magic (ISA) + offset of app_entry (16).
extern "C" __attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = { OPER_MAGIC, 16u, 0u, 0u };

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

extern "C" __attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  (void)arg;

  // volatile: computed on the board, not by the compiler at build time.
  volatile int   i1 = 3, i2 = 4;
  volatile float f1 = 1.5f, f2 = 2.25f;

  int   is = add (i1, i2);   // add<int>
  int   ip = prod (i1, i2);  // prod<int>
  float fs = add (f1, f2);   // add<float>:  ARM vadd.f32, RISC-V __addsf3
  float fp = prod (f1, f2);  // prod<float>: ARM vmul.f32, RISC-V __mulsf3

  // put_dec prints unsigned integers: floats are shown x1000.
  sys->put_dec (TAG "add<int>(3, 4)              = ", (uint32_t)is);
  sys->put_dec (TAG "prod<int>(3, 4)             = ", (uint32_t)ip);
  sys->put_dec (TAG "add<float>(1.5, 2.25)  x1000 = ", (uint32_t)(fs * 1000.0f));
  sys->put_dec (TAG "prod<float>(1.5, 2.25) x1000 = ", (uint32_t)(fp * 1000.0f));

  return (is == 7 && ip == 12 && fs == 3.75f && fp == 3.375f) ? 0 : -1;
}
