/*
 * semihost.c - output and exit through Arm semihosting.
 */
#include "test.h"

#include <smmu/smmu.h>

#include <stdarg.h>
#include <stdio.h>


static void
sh_write0 (const char* s)
{
  register unsigned r0 __asm__ ("r0") = 0x04u; /* SYS_WRITE0 */
  register const char* r1 __asm__ ("r1") = s;
  __asm__ volatile ("bkpt 0xAB" : "+r"(r0) : "r"(r1) : "memory");
}

void
tprintf (const char* fmt, ...)
{
  char buf[256];
  va_list ap;
  va_start (ap, fmt);
  vsnprintf (buf, sizeof buf, fmt, ap);
  va_end (ap);
  sh_write0 (buf);
}

void
test_exit (int code)
{
  register unsigned r0 __asm__ ("r0") = 0x18u; /* SYS_EXIT */
  register unsigned r1 __asm__ ("r1") = code == 0 ? 0x20026u : 0x20023u;
  __asm__ volatile ("bkpt 0xAB" : : "r"(r0), "r"(r1) : "memory");
  for (;;)
    {
    }
}

void
unexpected_exception (uint32_t* frame, uint32_t exc_return)
{
  uint32_t ipsr;
  __asm__ volatile ("mrs %0, ipsr" : "=r"(ipsr));
  tprintf ("\n!! unexpected exception %lu, pc 0x%08lx, lr 0x%08lx, "
           "EXC_RETURN 0x%08lx, CFSR 0x%08lx, HFSR 0x%08lx\n",
           (unsigned long)ipsr, (unsigned long)frame[6],
           (unsigned long)frame[5], (unsigned long)exc_return,
           (unsigned long)*(volatile uint32_t*)0xE000ED28u,
           (unsigned long)*(volatile uint32_t*)0xE000ED2Cu);
  test_exit (1);
}

/* The smmu cannot continue: report and stop. */
void
smmu_port_panic (const smmu_fault_info_t* info, const char* why)
{
  tprintf ("\n!! smmu panic: %s\n", why);
  if (info != NULL)
    tprintf ("   va 0x%08lx pc 0x%08lx insn %04x %04x write %u reason %u\n",
             (unsigned long)info->va, (unsigned long)info->pc, info->insn[0],
             info->insn[1], info->write, info->reason);
  test_exit (1);
}

__attribute__ ((naked)) void
smmu_hardfault_unhandled (void)
{
  __asm__ volatile ("tst lr, #4\n\t"
                    "ite eq\n\t"
                    "mrseq r0, msp\n\t"
                    "mrsne r0, psp\n\t"
                    "mov r1, lr\n\t"
                    "b unexpected_exception");
}

__attribute__ ((naked)) void
smmu_memmanage_unhandled (void)
{
  __asm__ volatile ("tst lr, #4\n\t"
                    "ite eq\n\t"
                    "mrseq r0, msp\n\t"
                    "mrsne r0, psp\n\t"
                    "mov r1, lr\n\t"
                    "b unexpected_exception");
}
