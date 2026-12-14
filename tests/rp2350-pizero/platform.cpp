/*
 * platform.cpp - the smmu test platform for the Pi-Zero RP2350B:
 * board start-up from the µOS++ cortexm-pico2 platform, output on the UART
 * (GPIO0, 115200 8N1) and over semihosting when a debugger is attached,
 * the DWT cycle counter, and the smmu port hooks (SIO spinlock 31).
 */

#include <cmsis_device.h>

#include <bsp/clocks.hpp>
#include <bsp/psram.hpp>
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
  constexpr std::uint32_t kQmiM1Timing = 0x400D0020u;
  constexpr std::uint32_t kPsramUncached = 0x15000000u;

  /* Copy of __vector_table (16 system + 52 RP2350 IRQs) in SRAM so
   * exception vector fetches never touch the XIP flash or its cache. */
  alignas (512) std::uint32_t g_ram_vectors[68];

  bool
  psram_verify_uncached (void)
  {
    volatile std::uint32_t* lo
        = reinterpret_cast<volatile std::uint32_t*> (kPsramUncached);
    volatile std::uint32_t* hi = reinterpret_cast<volatile std::uint32_t*> (
        kPsramUncached + (8u << 20) - 4u);
    *lo = 0xA55A1234u;
    *hi = 0x5AA5FEDCu;
    __asm__ volatile ("dmb sy" ::: "memory");
    return (*lo == 0xA55A1234u) && (*hi == 0x5AA5FEDCu);
  }
} // namespace

extern "C" const std::uint32_t __vector_table[68];

extern "C"
{
  void
  tprintf (const char* fmt, ...)
  {
    char buf[256];
    va_list ap;
    va_start (ap, fmt);
    vsnprintf (buf, sizeof buf, fmt, ap);
    va_end (ap);
    /* The UART wants CR LF. */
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
  test_exit (int code)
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
  tcycles (void)
  {
    return reg (0xE0001004u);
  }

  std::uint32_t
  tcpu_hz (void)
  {
    return PICO2_SYS_CLK_KHZ * 1000u;
  }

  bool
  platform_init (void)
  {
    clocks::init ();

    /* Relocate the vector table to SRAM so fault entry never hits flash. */
    for (unsigned i = 0; i < 68u; ++i)
      g_ram_vectors[i] = __vector_table[i];
    reg (0xE000ED08u) = reinterpret_cast<std::uint32_t> (g_ram_vectors);
    __asm__ volatile ("dsb\n\tisb" ::: "memory");

    uart::init ();
    reg (0xE000EDFCu) |= 1u << 24; /* DEMCR.TRCENA */
    reg (0xE0001004u) = 0;
    reg (0xE0001000u) |= 1u; /* DWT_CTRL.CYCCNTENA */

    bool ok = psram::init ();
#if PICO2_SYS_CLK_KHZ > 150000
    /* psram::init() hardcodes CLKDIV=2 (125 MHz SCK at 250 MHz, above the
     * APS6404's reliable window). Scale CLKDIV to keep SCK <= 75 MHz and
     * MIN_DESELECT to >= 50 ns, then verify through the uncached alias. */
    {
      constexpr std::uint32_t div = (PICO2_SYS_CLK_KHZ + 74999u) / 75000u;
      std::uint32_t min_des = (50u * PICO2_SYS_CLK_KHZ + 999999u) / 1000000u;
      if (min_des < 6u)
        min_des = 6u;
      if (min_des > 31u)
        min_des = 31u;
      reg (kQmiM1Timing) = (0x2u << 28)      /* PAGEBREAK = 1 KB */
                           | (3u << 23)      /* SELECT_HOLD = 3 */
                           | (1u << 30)      /* COOLDOWN = 1 */
                           | (1u << 8)       /* RXDELAY = 1 */
                           | (14u << 17)     /* MAX_SELECT <= 8 us */
                           | (min_des << 12) /* MIN_DESELECT >= 50 ns */
                           | (div & 0xFFu);
      __asm__ volatile ("dsb sy\n\tisb" ::: "memory");
      ok = psram_verify_uncached ();
    }
#else
    if (ok)
      ok = psram_verify_uncached ();
#endif
    return ok;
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
    tprintf ("\n!! smmu panic: %s\n", why);
    if (info != nullptr)
      tprintf ("   va 0x%08lx pc 0x%08lx insn %04x %04x write %u reason %u\n",
               (unsigned long)info->va, (unsigned long)info->pc,
               info->insn[0], info->insn[1], info->write, info->reason);
    tprintf ("RESULT: FAIL\n");
    test_exit (1);
  }

  void
  unexpected_exception (std::uint32_t* frame, std::uint32_t exc_return)
  {
    std::uint32_t ipsr;
    __asm__ volatile ("mrs %0, ipsr" : "=r"(ipsr));
    tprintf ("\n!! unexpected exception %lu, pc 0x%08lx, lr 0x%08lx, "
             "EXC_RETURN 0x%08lx, CFSR 0x%08lx, HFSR 0x%08lx, "
             "MMFAR 0x%08lx\n",
             (unsigned long)ipsr, (unsigned long)frame[6],
             (unsigned long)frame[5], (unsigned long)exc_return,
             (unsigned long)reg (0xE000ED28u),
             (unsigned long)reg (0xE000ED2Cu),
             (unsigned long)reg (0xE000ED34u));
    tprintf ("RESULT: FAIL\n");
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
}
