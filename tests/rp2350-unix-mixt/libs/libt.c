/*
 * libt.c - LIBT.ELF (ARM) / LIBT-RV.ELF (RISC-V): an app that uses the
 * libraries built here (*.LIB on the SD card). It defines none of the
 * functions it calls: at exec the OS finds the .LIB files that define
 * them (and what those import in turn), loads them as one group and links
 * the app against it. Returns the number of failed checks (0 = all pass).
 *
 *   both ISAs   FMIF (main's symbols), MYL1, MYL2 (constructors, printf,
 *               log, strcat in a library), PROV + CONS (a library that
 *               imports from another)
 *   ARM only    C1 + C2 + CPP3 (they import each other: a cycle; C++,
 *               hard float, malloc/new from the OS), CPPEH + EHX (an
 *               exception thrown in one library, caught in another),
 *               CPPSH (C++ constructor, vtable, new/delete)
 *
 * The expected values follow from the fixture sources (SCL's, unchanged),
 * in this call order: the calls change the libraries' state (e.g.
 * cpp3_orchestrate(1) is 34443 here, 34441 in SCL's test, which loads
 * fresh libraries for it). Checked by building the same sources for the
 * PC and running them.
 */
#include "unix.h"
#include <stdint.h>

/* MYL1, MYL2 */
unsigned int library_function (unsigned int x);
unsigned int library_function3 (unsigned int x);
unsigned int callback_f (unsigned int x);
unsigned int fff (unsigned int x);
char*        retstr (void);
unsigned int lf (unsigned int x);
unsigned int lf3 (unsigned int x);
/* PROV, CONS */
unsigned int cons_call (unsigned int x);
/* FMIF */
extern unsigned int fm_var;
#if defined(__arm__)
/* C1, C2, CPP3 */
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
/* CPPEH, EHX */
int      eh_selftest (int x);
int      eh_dyncast (int x);
uint32_t ehx_catch_cross (uint32_t x);
/* CPPSH */
void*    cppsh_make (uint32_t seed);
uint32_t cppsh_compute (void* w, uint32_t x);
uint32_t cppsh_instances (void);
void     cppsh_free (void* w);
#endif

static int s_fail;

static void
check (const char* what, uint32_t got, uint32_t want)
{
  printf ("  [%s] %s = %u (want %u)\n", got == want ? "PASS" : "FAIL", what,
          (unsigned)got, (unsigned)want);
  if (got != want)
    s_fail++;
}

int
main (int argc, char** argv)
{
  (void)argc;
  (void)argv;
  printf ("LIBT: functions from .LIB files, linked at exec\n");

  /* MYL1: its constructor doubled aa (10 -> 20) and set bb = 40. */
  check ("MYL1 library_function(42) = 42+3+aa (constructor ran)", library_function (42u), 65u);
  check ("MYL1 callback_f(1) = AA + f(aa+bb+1) (FMIF's AA, f)", callback_f (1u), 188u);
  check ("MYL1 fff(1) = AA+BB+1", fff (1u), 61u);
  check ("MYL1 library_function3(2) (FMIF's w)", library_function3 (2u), 105u);
  check ("MYL1 retstr() is \"Hello mylib1!\"", strcmp (retstr (), "Hello mylib1!") == 0, 1u);
  /* MYL2: its constructor doubled aaa (10 -> 20). */
  check ("MYL2 lf(7) = 7+3+aaa", lf (7u), 30u);
  check ("MYL2 lf3(2) (FMIF's w)", lf3 (2u), 80u);
  check ("CONS cons_call(5) = PROV prov_value(5)+1", cons_call (5u), 106u);
  check ("FMIF fm_var", fm_var, 170u);
#if defined(__arm__)
  check ("C1 c1_call_c2(5) (C1 -> C2)", c1_call_c2 (5u), 17467u);
  check ("C2 c2_chain(5) (C2 -> C1 -> FMIF)", c2_chain (5u), 13704u);
  check ("C1 c1_use_fm() (FMIF's fm_var, fm_info)", c1_use_fm (), 611u);
  check ("C2 c2_data, c2_const (data of a library)", c2_data == 0x2200u && c2_const == 0x02C0u, 1u);
  check ("CPP3 cpp3_orchestrate(1) (CPP3 -> C2 -> CPP3 -> FMIF)", cpp3_orchestrate (1u), 34443u);
  check ("CPP3 cpp3_heap(8) (malloc, new from the OS)", cpp3_heap (8u), 533u);
  check ("CPP3 cpp3_recurse(6) (CPP3 <-> C2, depth 6)", cpp3_recurse (6u), 21u);
  check ("CPP3 cpp3_float_cross(10) (float CPP3 -> C2)", cpp3_float_cross (10u), 8714u);
  {
    uint32_t r = cpp3_method (2u, 100u);
    check ("CPP3 cpp3_method(2,100) in 1..999999 (sinf, cosf, logf, sqrtf)", r > 0u && r < 1000000u, 1u);
  }
  check ("CPP3 cpp3_made() (its C++ constructor ran)", cpp3_made () != 0u, 1u);
  check ("CPPEH eh_selftest(1) (throw, catch in one library)", (uint32_t)eh_selftest (1), 98u);
  check ("CPPEH eh_dyncast(0) (dynamic_cast)", (uint32_t)eh_dyncast (0), 2u);
  check ("EHX ehx_catch_cross(1) (CPPEH throws, EHX catches)", ehx_catch_cross (1u), 1007u);
  check ("CPPSH cppsh_instances() (its constructor ran)", cppsh_instances (), 1000u);
  {
    void* w = cppsh_make (5u);
    check ("CPPSH cppsh_compute(make(5), 2) = 5 + 2*17 (vtable)", w ? cppsh_compute (w, 2u) : 0u, 39u);
    check ("CPPSH cppsh_instances() after make", cppsh_instances (), 1001u);
    cppsh_free (w);
  }
#endif
  printf ("LIBT: %d check(s) failed\n", s_fail);
  return s_fail;
}
