/*
 * myl.c - myl-fmif-myl1-myl2-{arm,riscv}.elf: mylib1 and mylib2 (their
 * constructors, printf, log, strcat in a library), which import main's
 * symbols from fmif.
 */
#include "check.h"

unsigned int        library_function (unsigned int x);
unsigned int        library_function3 (unsigned int x);
unsigned int        callback_f (unsigned int x);
unsigned int        fff (unsigned int x);
char*               retstr (void);
unsigned int        lf (unsigned int x);
unsigned int        lf3 (unsigned int x);
extern unsigned int fm_var;

int
main (int argc, char** argv)
{
  (void)argc;
  printf ("%s: fmif, myl1, myl2\n", argv[0]);
  /* myl1: its constructor doubled aa (10 -> 20) and set bb = 40. */
  check ("myl1 library_function(42) = 42+3+aa (constructor ran)", library_function (42u), 65u);
  check ("myl1 callback_f(1) = AA + f(aa+bb+1) (fmif's AA, f)", callback_f (1u), 188u);
  check ("myl1 fff(1) = AA+BB+1", fff (1u), 61u);
  check ("myl1 library_function3(2) (fmif's w)", library_function3 (2u), 105u);
  check ("myl1 retstr() is \"Hello mylib1!\"", strcmp (retstr (), "Hello mylib1!") == 0, 1u);
  /* myl2: its constructor doubled aaa (10 -> 20). */
  check ("myl2 lf(7) = 7+3+aaa", lf (7u), 30u);
  check ("myl2 lf3(2) (fmif's w)", lf3 (2u), 80u);
  check ("fmif fm_var", fm_var, 170u);
  return check_end (argv[0]);
}
