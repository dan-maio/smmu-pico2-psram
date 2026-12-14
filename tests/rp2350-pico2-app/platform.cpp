/*
 * platform.cpp - Standard Raspberry Pi Pico 2 (RP2350A, 4 MB Flash, 520 KB
 * SRAM, no PSRAM) board support for rp2350-pico2-app.
 */

#include <cmsis_device.h>

#include <bsp/clocks.hpp>
#include <bsp/uart.hpp>

#include <smmu/smmu-port.h>
#include <smmu/smmu.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>

#if !defined(PICO2_SYS_CLK_KHZ)
#define PICO2_SYS_CLK_KHZ 150000
#endif

namespace
{
  inline volatile std::uint32_t&
  reg (std::uint32_t a)
  {
    return *reinterpret_cast<volatile std::uint32_t*> (a);
  }

  bool
  debugger (void)
  {
    return (reg (0xE000EDF0u) & 1u) != 0; /* DHCSR.C_DEBUGEN */
  }

  void
  semi_write0 (const char* s)
  {
    if (!debugger ())
      return;
    register unsigned r0 __asm__ ("r0") = 0x04u;
    register const char* r1 __asm__ ("r1") = s;
    __asm__ volatile ("bkpt 0xAB" : "+r"(r0) : "r"(r1) : "memory");
  }

  constexpr std::uint32_t kSioCpuid = 0xD0000000u;
  constexpr std::uint32_t kSioSpinlock31 = 0xD0000100u + 31u * 4u;

  /* SRAM copy of __vector_table (16 system + 52 RP2350 IRQs). */
  alignas (512) std::uint32_t g_ram_vectors[68];
} // namespace

extern "C" const std::uint32_t __vector_table[68];

extern "C"
{
  void
  aprintf (const char* fmt, ...)
  {
    char buf[256];
    va_list ap;
    va_start (ap, fmt);
    vsnprintf (buf, sizeof buf, fmt, ap);
    va_end (ap);
    char out[300];
    unsigned j = 0;
    for (unsigned i = 0; buf[i] && j < sizeof out - 2; ++i)
      {
        if (buf[i] == '\n')
          out[j++] = '\r';
        out[j++] = buf[i];
      }
    out[j] = 0;
    uart::write (out);
    semi_write0 (buf);
  }

  [[noreturn]] void
  app_exit (int code)
  {
    uart::flush ();
    if (debugger ())
      {
        register unsigned r0 __asm__ ("r0") = 0x18u;
        register unsigned r1 __asm__ ("r1") = code == 0 ? 0x20026u : 0x20023u;
        __asm__ volatile ("bkpt 0xAB" : : "r"(r0), "r"(r1) : "memory");
      }
    for (;;)
      {
        __asm__ volatile ("wfi");
      }
  }

  std::uint32_t
  app_cycles (void)
  {
    return reg (0xE0001004u);
  }

  std::uint32_t
  app_cpu_hz (void)
  {
    return PICO2_SYS_CLK_KHZ * 1000u;
  }

  std::uint32_t
  app_us_from_cycles (std::uint32_t cyc)
  {
    return static_cast<std::uint32_t> (
        (static_cast<std::uint64_t> (cyc) * 1000000u) / app_cpu_hz ());
  }

  void
  platform_init (void)
  {
    clocks::init ();

    /* Relocate vector table into SRAM so fault entry never hits Flash XIP. */
    for (unsigned i = 0; i < 68u; ++i)
      g_ram_vectors[i] = __vector_table[i];
    reg (0xE000ED08u) = reinterpret_cast<std::uint32_t> (g_ram_vectors);
    __asm__ volatile ("dsb\n\tisb" ::: "memory");

    uart::init ();
    reg (0xE000EDFCu) |= 1u << 24; /* DEMCR.TRCENA */
    reg (0xE0001004u) = 0;
    reg (0xE0001000u) |= 1u; /* DWT_CTRL.CYCCNTENA */
  }

  /* ---- smmu port ------------------------------------------------------ */

  unsigned
  smmu_port_cpu_id (void)
  {
    return reg (kSioCpuid) & 1u;
  }

  std::uint32_t
  smmu_port_lock (void)
  {
    std::uint32_t pm;
    __asm__ volatile ("mrs %0, primask\n\tcpsid i" : "=r"(pm)::"memory");
    while (reg (kSioSpinlock31) == 0)
      {
      }
    __asm__ volatile ("dmb" ::: "memory");
    return pm;
  }

  void
  smmu_port_unlock (std::uint32_t state)
  {
    __asm__ volatile ("dmb" ::: "memory");
    reg (kSioSpinlock31) = 1u;
    __asm__ volatile ("msr primask, %0" ::"r"(state) : "memory");
  }

  [[noreturn]] void
  smmu_port_panic (const smmu_fault_info_t* info, const char* why)
  {
    aprintf ("\n!! smmu panic: %s\n", why);
    if (info != nullptr)
      aprintf ("   va 0x%08lx pc 0x%08lx insn %04x %04x write %u reason %u\n",
               (unsigned long)info->va, (unsigned long)info->pc,
               info->insn[0], info->insn[1], info->write, info->reason);
    aprintf ("RESULT: FAIL\n");
    app_exit (1);
  }

  void
  unexpected_exception (std::uint32_t* frame, std::uint32_t exc_return)
  {
    std::uint32_t ipsr;
    __asm__ volatile ("mrs %0, ipsr" : "=r"(ipsr));
    aprintf ("\n!! unexpected exception %lu, pc 0x%08lx, lr 0x%08lx, "
             "EXC_RETURN 0x%08lx, CFSR 0x%08lx, HFSR 0x%08lx, "
             "MMFAR 0x%08lx\n",
             (unsigned long)ipsr, (unsigned long)frame[6],
             (unsigned long)frame[5], (unsigned long)exc_return,
             (unsigned long)reg (0xE000ED28u),
             (unsigned long)reg (0xE000ED2Cu),
             (unsigned long)reg (0xE000ED34u));
    aprintf ("RESULT: FAIL\n");
    app_exit (1);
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
}
