/*
 * crt0.c - the start of every .ELF app built with libunix.
 *
 * The OS calls app_entry (sys, arg) in the process's own thread, after the
 * constructors of global objects and before their destructors. arg is the
 * address of the process's command line (unix_args_t, in its slot).
 */
#include "../unix_abi.h"

const unix_api_t* __unix_sys; /* used by libunix's calls into the OS */

int main (int argc, char** argv);

__attribute__ ((section (".text.app_entry"), used)) int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  __unix_sys            = sys;
  const unix_args_t* a = (const unix_args_t*)(uintptr_t)arg;
  return main ((int)a->argc, (char**)a->argv);
}
