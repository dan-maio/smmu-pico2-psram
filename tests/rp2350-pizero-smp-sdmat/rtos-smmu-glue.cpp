/*
 * rtos-smmu-glue.cpp - µOS++ IIIe SMP + smmu integration glue for the
 *                      Waveshare RP2350-PiZero (dual Cortex-M33 SMP).
 *
 * Replaces the default rtos-glue.cpp so smmu-fault-m33.S owns
 * MemManage_Handler and HardFault_Handler and chains non-smmu faults cleanly
 * to fault_report(). Also initializes clocks (150/250 MHz), UART0, LED (GP5),
 * QSPI PSRAM (GP47), DWT cycle counter, and SIO spinlock 31 for smmu.
 */

#include <cmsis_device.h>

#include <bsp/clocks.hpp>
#include <bsp/led.hpp>
#include <bsp/psram.hpp>
#include <bsp/rp2350.hpp>
#include <bsp/uart.hpp>

#include <smmu/smmu-port.h>
#include <smmu/smmu.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>

#if !defined(PICO2_SYS_CLK_KHZ)
#define PICO2_SYS_CLK_KHZ 250000
#endif

namespace
{
  using rp2350::reg;

  constexpr std::uint32_t kSioCpuid = 0xD0000000u;
  constexpr std::uint32_t kSioSpinlock31 = 0xD0000100u + 31u * 4u;
  constexpr std::uint32_t kQmiM1Timing = 0x400D0020u;
  constexpr std::uint32_t kPsramUncached = 0x15000000u;

  bool g_psram_ok = false;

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

/* Symbols expected by micro-os-plus-iii-cortexm/src/rtos/os-core-rp2350.cpp */
extern "C"
{
  volatile void* g_sw_old = nullptr;
  volatile void* g_sw_new = nullptr;
  volatile void* g_sw_outsp = nullptr;
  const char* g_sw_old_name = "none";
  const char* g_sw_new_name = "none";
  volatile unsigned long g_sw_count = 0;
  const char* g_sw_hist[8] = { 0 };
  volatile unsigned g_boot_stage = 0;

  void
  g_boot_mark (unsigned s)
  {
    g_boot_stage = s;
  }

  void os_startup_initialize_free_store (void* heap_address,
                                         unsigned int heap_size_bytes);
  extern char _Heap_Begin;
  extern char _Heap_Limit;
}

namespace os
{
  namespace rtos
  {
    namespace port
    {
      volatile void* os_dbg_last_frame = nullptr;
    }
  }
}

extern "C"
{
  void
  core_enable_dwt (void)
  {
    reg (0xE000EDFCu) |= 1u << 24; /* DEMCR.TRCENA */
    reg (0xE0001004u) = 0;         /* DWT_CYCCNT */
    reg (0xE0001000u) |= 1u;       /* DWT_CTRL.CYCCNTENA */
  }

  bool
  platform_psram_ok (void)
  {
    return g_psram_ok;
  }

  __attribute__ ((constructor (101))) static void
  pico2_early_init (void)
  {
    clocks::init ();
    uart::init ();
    led::init ();
    core_enable_dwt ();

    bool ok = psram::init ();
#if PICO2_SYS_CLK_KHZ > 150000
    {
      constexpr std::uint32_t div = (PICO2_SYS_CLK_KHZ + 74999u) / 75000u;
      std::uint32_t min_des = (50u * PICO2_SYS_CLK_KHZ + 999999u) / 1000000u;
      if (min_des < 6u)
        min_des = 6u;
      if (min_des > 31u)
        min_des = 31u;
      reg (kQmiM1Timing) = (0x2u << 28) | (3u << 23) | (1u << 30) | (1u << 8)
                           | (14u << 17) | (min_des << 12) | (div & 0xFFu);
      __asm__ volatile ("dsb sy\n\tisb" ::: "memory");
      ok = psram_verify_uncached ();
    }
#else
    if (ok)
      ok = psram_verify_uncached ();
#endif
    g_psram_ok = ok;

    os_startup_initialize_free_store (
        &_Heap_Begin,
        static_cast<unsigned int> (&_Heap_Limit - &_Heap_Begin));
  }

  /* Thread-safe / dual-core console output (UART0 + SWD semihosting). */
  void
  aprintf (const char* fmt, ...)
  {
    char buf[256];
    va_list ap;
    va_start (ap, fmt);
    vsnprintf (buf, sizeof buf, fmt, ap);
    va_end (ap);
    uart::write (buf);
    if (rp2350::cpu_id () == 0u)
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
      __asm__ volatile ("wfi");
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

  /* ---- smmu SMP port hooks (SIO spinlock 31; kernel=0, UART=1, bar=2/3) */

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
    while (reg (kSioSpinlock31) == 0u)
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
    aprintf ("\n!! smmu panic (core %u): %s\n", smmu_port_cpu_id (), why);
    if (info != nullptr)
      aprintf ("   va 0x%08lx pc 0x%08lx insn %04x %04x write %u reason %u\n",
               (unsigned long)info->va, (unsigned long)info->pc,
               info->insn[0], info->insn[1], info->write, info->reason);
    aprintf ("RESULT: FAIL\n");
    app_exit (1);
  }

  volatile bool g_core1_faulted = false;
  char g_core1_fault_buf[256];

  void
  fault_report (unsigned long* frame, const char* which)
  {
    unsigned cpu = rp2350::cpu_id ();
    char buf[256];
    std::snprintf (
        buf, sizeof buf,
        "\n!! %s on core %u: boot=0x%lx CFSR=0x%08lx HFSR=0x%08lx "
        "MMFAR=0x%08lx BFAR=0x%08lx PC=0x%08lx LR=0x%08lx xPSR=0x%08lx\n",
        which, cpu, static_cast<unsigned long> (g_boot_stage),
        static_cast<unsigned long> (reg (0xE000ED28u)),
        static_cast<unsigned long> (reg (0xE000ED2Cu)),
        static_cast<unsigned long> (reg (0xE000ED34u)),
        static_cast<unsigned long> (reg (0xE000ED38u)),
        frame ? frame[6] : 0ul, frame ? frame[5] : 0ul,
        frame ? frame[7] : 0ul);
    uart::write (buf);
    if (cpu == 0u)
      {
        semi_write0 (buf);
        uart::write ("RESULT: FAIL\n");
        semi_write0 ("RESULT: FAIL\n");
        app_exit (1);
      }
    /* Core 1: hand message to Core 0 (only Core 0 runs semihosting exit). */
    for (unsigned i = 0; i < sizeof g_core1_fault_buf - 1u && buf[i]; ++i)
      g_core1_fault_buf[i] = buf[i];
    __asm__ volatile ("dmb" ::: "memory");
    g_core1_faulted = true;
    for (;;)
      __asm__ volatile ("wfi");
  }

  __attribute__ ((naked)) void
  BusFault_Handler (void)
  {
    __asm__ volatile ("tst lr, #4\n\t"
                      "ite eq\n\t"
                      "mrseq r0, msp\n\t"
                      "mrsne r0, psp\n\t"
                      "ldr r1, =1f\n\t"
                      "b fault_report\n\t"
                      "1: .asciz \"BUSFAULT\"\n\t"
                      ".align 2\n\t");
  }

  __attribute__ ((naked)) void
  UsageFault_Handler (void)
  {
    __asm__ volatile ("tst lr, #4\n\t"
                      "ite eq\n\t"
                      "mrseq r0, msp\n\t"
                      "mrsne r0, psp\n\t"
                      "ldr r1, =1f\n\t"
                      "b fault_report\n\t"
                      "1: .asciz \"USAGEFAULT\"\n\t"
                      ".align 2\n\t");
  }

  __attribute__ ((naked)) void
  smmu_memmanage_unhandled (void)
  {
    __asm__ volatile ("tst lr, #4\n\t"
                      "ite eq\n\t"
                      "mrseq r0, msp\n\t"
                      "mrsne r0, psp\n\t"
                      "ldr r1, =1f\n\t"
                      "b fault_report\n\t"
                      "1: .asciz \"MEMMANAGE\"\n\t"
                      ".align 2\n\t");
  }

  __attribute__ ((naked)) void
  smmu_hardfault_unhandled (void)
  {
    __asm__ volatile ("tst lr, #4\n\t"
                      "ite eq\n\t"
                      "mrseq r0, msp\n\t"
                      "mrsne r0, psp\n\t"
                      "ldr r1, =1f\n\t"
                      "b fault_report\n\t"
                      "1: .asciz \"HARDFAULT\"\n\t"
                      ".align 2\n\t");
  }
}
