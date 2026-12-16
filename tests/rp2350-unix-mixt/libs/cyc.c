/*
 * cyc.c - cyc-fmif-c1-c2-cpp3-arm.elf: c1, c2 and cpp3 import each other
 * (a cycle, loaded as one group), and fmif; C++, hard float (sinf, cosf,
 * logf, sqrtf from the OS), malloc and new from the OS. ARM only.
 */
#include "check.h"

uint32_t              c1_call_c2 (uint32_t x);
uint32_t              c2_chain (uint32_t x);
uint32_t              c1_use_fm (void);
extern uint32_t       c2_data;
extern const uint32_t c2_const;
uint32_t              cpp3_orchestrate (uint32_t x);
uint32_t              cpp3_heap (uint32_t n);
uint32_t              cpp3_recurse (uint32_t d);
uint32_t              cpp3_float_cross (uint32_t x);
uint32_t              cpp3_method (uint32_t seed, uint32_t x);
uint32_t              cpp3_made (void);

int
main (int argc, char** argv)
{
  (void)argc;
  printf ("%s: fmif, c1, c2, cpp3\n", argv[0]);
  check ("c1 c1_call_c2(5) (c1 -> c2)", c1_call_c2 (5u), 17467u);
  check ("c2 c2_chain(5) (c2 -> c1 -> fmif)", c2_chain (5u), 13704u);
  check ("c1 c1_use_fm() (fmif's fm_var, fm_info)", c1_use_fm (), 611u);
  check ("c2 c2_data, c2_const (data of a library)", c2_data == 0x2200u && c2_const == 0x02C0u, 1u);
  /* 34443 here; SCL's test gets 34441 with freshly loaded libraries. */
  check ("cpp3 cpp3_orchestrate(1) (cpp3 -> c2 -> cpp3 -> fmif)", cpp3_orchestrate (1u), 34443u);
  check ("cpp3 cpp3_heap(8) (malloc, new from the OS)", cpp3_heap (8u), 533u);
  check ("cpp3 cpp3_recurse(6) (cpp3 <-> c2, depth 6)", cpp3_recurse (6u), 21u);
  check ("cpp3 cpp3_float_cross(10) (float cpp3 -> c2)", cpp3_float_cross (10u), 8714u);
  {
    uint32_t r = cpp3_method (2u, 100u);
    check ("cpp3 cpp3_method(2,100) in 1..999999 (sinf, cosf, logf, sqrtf)", r > 0u && r < 1000000u, 1u);
  }
  check ("cpp3 cpp3_made() (its C++ constructor ran)", cpp3_made () != 0u, 1u);
  return check_end (argv[0]);
}
