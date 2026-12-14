/*
 * smmu-bench - measure the real costs behind the software MMU design
 * (docs/SOFTWARE-MMU.md, sections 9 and 12) on the Pi-Zero RP2350B.
 *
 * Bare metal, no RTOS, single core, the whole image running from SRAM (the
 * µOS++ cortexm-pico2 RAM-exec start-up). Times are read from the DWT cycle
 * counter and printed in cycles and in nanoseconds.
 *
 * What is measured:
 *   1. one access to the trap window, for three handler depths:
 *        bare     exception entry, skip the instruction, return
 *        emulate  + decode, SIO spinlock, mapping and page table lookup,
 *                 the access on the frame, register write-back
 *        emul+fp  + saving/restoring s0-s31 (needed for VLDR/VSTR)
 *      and the emul+fp path entered as an escalated HardFault (PRIMASK set);
 *   2. the baselines: SRAM, PSRAM through the XIP cache (hit and miss), and
 *      PSRAM through the uncached alias;
 *   3. 1 KB and 4 KB page copies between SRAM and PSRAM.
 *
 * Every loop is a small fixed assembly sequence, so the instruction encodings
 * are known. The reported "per op" figures include the loop overhead (a
 * subtract and a branch, about 2 to 3 cycles), which is why SRAM shows a few
 * cycles rather than one.
 */

#include <cmsis_device.h>

#include <bsp/clocks.hpp>
#include <bsp/psram.hpp>
#include <bsp/uart.hpp>

#include <cstdint>

#if !defined(PICO2_SYS_CLK_KHZ)
#define PICO2_SYS_CLK_KHZ 150000
#endif

// ---------------------------------------------------------------------------
// Configuration of the toy software MMU used by the handler.

namespace
{
  constexpr std::uint32_t kWinBase = 0x60000000u;
  constexpr std::uint32_t kWinSize = 64u * 1024u;
  constexpr std::uint32_t kPageShift = 12u;
  constexpr std::uint32_t kPageSize = 1u << kPageShift;
  constexpr std::uint32_t kPages = kWinSize / kPageSize;

  constexpr std::uint32_t kPsramCached = 0x11000000u;
  constexpr std::uint32_t kPsramUncached = 0x15000000u; // NOCACHE_NOALLOC, CS1
  constexpr std::uint32_t kPsramSize = 8u * 1024u * 1024u;

  constexpr std::uint32_t kSioSpinlock31 = 0xD000017Cu;

  struct pte_t
  {
    std::uint16_t frame;
    std::uint8_t flags;
    std::uint8_t pad;
  };
  constexpr std::uint8_t kPresent = 1u, kAccessed = 2u, kDirty = 4u;

  struct map_t
  {
    std::uint32_t start, end;
    std::uint32_t prot;
  };

  alignas (8) std::uint8_t g_frames[kPages][kPageSize];
  pte_t g_pte[kPages];
  std::uint32_t g_next_frame;

  // Four mappings, the real one last, so the lookup does a realistic amount
  // of work (the design allows up to 8 per space).
  map_t g_maps[4] = {
    { 0x60F00000u, 0x60F10000u, 1u },
    { 0x60E00000u, 0x60E10000u, 1u },
    { 0x60D00000u, 0x60D10000u, 3u },
    { kWinBase, kWinBase + kWinSize, 3u },
  };

  alignas (8) std::uint8_t g_sram_page[2][kPageSize];
  volatile std::uint32_t g_sram_word;
} // namespace

extern "C"
{
  volatile std::uint32_t g_bench_mode;
  volatile std::uint32_t g_faults;
  volatile std::uint32_t g_unsupported;
  volatile std::uint32_t g_mmfar_mismatch;
  volatile std::uint32_t g_segv;
}

// ---------------------------------------------------------------------------
// The emulation path (modes 1 and 2). Decodes the word loads and stores the
// benchmark and the correctness test use: 16-bit immediate and register
// offset, 32-bit immediate (12-bit and 8-bit with pre/post-index) and
// register offset.

namespace
{
  inline std::uint32_t
  get_reg (const std::uint32_t* f, const std::uint32_t* s, unsigned r)
  {
    if (r < 4)
      return f[r];
    if (r < 12)
      return s[1 + r - 4];
    if (r == 12)
      return f[4];
    if (r == 14)
      return f[5];
    return 0; // SP/PC as base: not used by the benchmark
  }

  inline void
  set_reg (std::uint32_t* f, std::uint32_t* s, unsigned r, std::uint32_t v)
  {
    if (r < 4)
      f[r] = v;
    else if (r < 12)
      s[1 + r - 4] = v;
    else if (r == 12)
      f[4] = v;
    else if (r == 14)
      f[5] = v;
  }

  inline std::uint32_t
  lock (void)
  {
    std::uint32_t pm;
    __asm__ volatile ("mrs %0, primask\n cpsid i" : "=r"(pm)::"memory");
    while (*reinterpret_cast<volatile std::uint32_t*> (kSioSpinlock31) == 0)
      {
      }
    __asm__ volatile ("dmb" ::: "memory");
    return pm;
  }

  inline void
  unlock (std::uint32_t pm)
  {
    __asm__ volatile ("dmb" ::: "memory");
    *reinterpret_cast<volatile std::uint32_t*> (kSioSpinlock31) = 1u;
    __asm__ volatile ("msr primask, %0" ::"r"(pm) : "memory");
  }

  // Translate under the lock. Returns nullptr for a segmentation fault.
  inline std::uint8_t*
  translate (std::uint32_t va, bool write)
  {
    const map_t* m = nullptr;
    for (const auto& mm : g_maps)
      {
        if (va >= mm.start && va < mm.end)
          {
            m = &mm;
            break;
          }
      }
    if (m == nullptr || (write && (m->prot & 2u) == 0))
      return nullptr;
    std::uint32_t off = va - kWinBase;
    pte_t& p = g_pte[off >> kPageShift];
    if ((p.flags & kPresent) == 0)
      {
        // Page-in: zero fill (only happens before the timed loops).
        p.frame = static_cast<std::uint16_t> (g_next_frame++);
        std::uint32_t* d = reinterpret_cast<std::uint32_t*> (g_frames[p.frame]);
        for (std::uint32_t i = 0; i < kPageSize / 4; ++i)
          d[i] = 0;
        p.flags = kPresent;
      }
    p.flags = static_cast<std::uint8_t> (p.flags | kAccessed
                                         | (write ? kDirty : 0u));
    return &g_frames[p.frame][off & (kPageSize - 1u)];
  }
} // namespace

extern "C" void
bench_emulate (std::uint32_t* f, std::uint32_t* s)
{
  g_faults = g_faults + 1;

  const std::uint32_t pc = f[6];
  const std::uint16_t hw1 = *reinterpret_cast<const std::uint16_t*> (pc);
  unsigned rt = 0, rn = 0, len = 2;
  bool load = false, wb = false, ok = true;
  std::uint32_t addr = 0, wbval = 0;

  if ((hw1 & 0xF000u) == 0x6000u) // LDR/STR (immediate) T1
    {
      load = (hw1 & 0x0800u) != 0;
      rt = hw1 & 7u;
      rn = (hw1 >> 3) & 7u;
      addr = get_reg (f, s, rn) + (((hw1 >> 6) & 31u) << 2);
    }
  else if ((hw1 & 0xFC00u) == 0x5000u // STR/LDR (register) T1: 000, 100
           && (((hw1 >> 9) & 7u) == 0u || ((hw1 >> 9) & 7u) == 4u))
    {
      load = ((hw1 >> 9) & 7u) == 4u;
      rt = hw1 & 7u;
      rn = (hw1 >> 3) & 7u;
      addr = get_reg (f, s, rn) + get_reg (f, s, (hw1 >> 6) & 7u);
    }
  else if ((hw1 & 0xFFE0u) == 0xF8C0u || (hw1 & 0xFFE0u) == 0xF840u)
    {
      // 32-bit word: F8C/F8D = imm12; F84/F85 = imm8 or register.
      const std::uint16_t hw2
          = *reinterpret_cast<const std::uint16_t*> (pc + 2);
      len = 4;
      load = (hw1 & 0x0010u) != 0;
      rn = hw1 & 15u;
      rt = hw2 >> 12;
      const std::uint32_t base = get_reg (f, s, rn);
      if (hw1 & 0x0080u)
        addr = base + (hw2 & 0x0FFFu);
      else if (hw2 & 0x0800u)
        {
          const std::uint32_t imm = hw2 & 0xFFu;
          const bool p = (hw2 & 0x0400u) != 0, u = (hw2 & 0x0200u) != 0;
          const std::uint32_t oa = u ? base + imm : base - imm;
          addr = p ? oa : base;
          wb = (hw2 & 0x0100u) != 0;
          wbval = oa;
        }
      else if ((hw2 & 0x0FC0u) == 0)
        addr = base + (get_reg (f, s, hw2 & 15u) << ((hw2 >> 4) & 3u));
      else
        ok = false;
    }
  else
    ok = false;

  if (!ok)
    {
      g_unsupported = g_unsupported + 1;
    }
  else
    {
      if (addr != *reinterpret_cast<volatile std::uint32_t*> (0xE000ED34u))
        g_mmfar_mismatch = g_mmfar_mismatch + 1;

      std::uint32_t pm = lock ();
      std::uint8_t* p = translate (addr, !load);
      std::uint32_t v = 0;
      if (p == nullptr)
        g_segv = g_segv + 1;
      else if (load)
        v = *reinterpret_cast<std::uint32_t*> (p);
      else
        *reinterpret_cast<std::uint32_t*> (p) = get_reg (f, s, rt);
      unlock (pm);

      if (load)
        set_reg (f, s, rt, v);
      if (wb)
        set_reg (f, s, rn, wbval);
    }

  f[6] = pc + len;
  *reinterpret_cast<volatile std::uint8_t*> (0xE000ED28u) = 0xFFu; // MMFSR
  if (s[0] != 0)
    *reinterpret_cast<volatile std::uint32_t*> (0xE000ED2Cu) = 1u << 30;
}

// ---------------------------------------------------------------------------
// Output: UART and, when a debugger is attached, semihosting.

namespace
{
  bool
  debugger (void)
  {
    return (*reinterpret_cast<volatile std::uint32_t*> (0xE000EDF0u) & 1u)
           != 0;
  }

  void
  semi_write0 (const char* str)
  {
    if (!debugger ())
      return;
    register unsigned r0 __asm__ ("r0") = 0x04u;
    register const char* r1 __asm__ ("r1") = str;
    __asm__ volatile ("bkpt 0xAB" : "+r"(r0) : "r"(r1) : "memory");
  }

  [[noreturn]] void
  semi_exit (bool pass)
  {
    if (debugger ())
      {
        register unsigned r0 __asm__ ("r0") = 0x18u;
        register unsigned r1 __asm__ ("r1") = pass ? 0x20026u : 0x20023u;
        __asm__ volatile ("bkpt 0xAB" : : "r"(r0), "r"(r1) : "memory");
      }
    for (;;)
      {
      }
  }

  char g_line[160];
  unsigned g_len;

  void
  put (const char* str)
  {
    while (*str && g_len < sizeof (g_line) - 1)
      g_line[g_len++] = *str++;
  }

  void
  put_u (std::uint32_t v, unsigned width = 0)
  {
    char b[12];
    int i = 0;
    do
      {
        b[i++] = static_cast<char> ('0' + v % 10u);
        v /= 10u;
      }
    while (v);
    for (unsigned w = static_cast<unsigned> (i); w < width; ++w)
      put (" ");
    while (i)
      {
        char c[2] = { b[--i], 0 };
        put (c);
      }
  }

  void
  put_hex (std::uint32_t v)
  {
    static const char* d = "0123456789abcdef";
    put ("0x");
    for (int sh = 28; sh >= 0; sh -= 4)
      {
        char c[2] = { d[(v >> sh) & 15u], 0 };
        put (c);
      }
  }

  // Fixed point with one decimal: v10 is the value times 10.
  void
  put_d1 (std::uint32_t v10, unsigned width)
  {
    put_u (v10 / 10u, width > 2 ? width - 2 : 0);
    put (".");
    put_u (v10 % 10u);
  }

  void
  flush_line (void)
  {
    put ("\n");
    g_line[g_len] = 0;
    uart::write (g_line);
    semi_write0 (g_line);
    g_len = 0;
  }

  void
  say (const char* str)
  {
    put (str);
    flush_line ();
  }
} // namespace

// ---------------------------------------------------------------------------
// Timing.

namespace
{
  inline std::uint32_t
  cyc (void)
  {
    return *reinterpret_cast<volatile std::uint32_t*> (0xE0001004u);
  }

  bool
  dwt_enable (void)
  {
    *reinterpret_cast<volatile std::uint32_t*> (0xE000EDFCu) |= 1u << 24;
    volatile std::uint32_t& ctrl
        = *reinterpret_cast<volatile std::uint32_t*> (0xE0001000u);
    if (ctrl & (1u << 25)) // NOCYCCNT
      return false;
    *reinterpret_cast<volatile std::uint32_t*> (0xE0001004u) = 0;
    ctrl |= 1u;
    return true;
  }

  // n x `ldr r3, [a]` (16-bit T1).
  __attribute__ ((noinline)) std::uint32_t
  loop_ldr16 (std::uint32_t a, std::uint32_t n)
  {
    std::uint32_t t0 = cyc ();
    __asm__ volatile ("1: ldr r3, [%[a]]\n"
                      "   subs %[n], %[n], #1\n"
                      "   bne 1b\n"
                      : [n] "+l"(n)
                      : [a] "l"(a)
                      : "r3", "cc", "memory");
    return cyc () - t0;
  }

  // n x `str r3, [a]` (16-bit T1).
  __attribute__ ((noinline)) std::uint32_t
  loop_str16 (std::uint32_t a, std::uint32_t n)
  {
    std::uint32_t t0 = cyc ();
    __asm__ volatile ("   movs r3, #42\n"
                      "1: str r3, [%[a]]\n"
                      "   subs %[n], %[n], #1\n"
                      "   bne 1b\n"
                      : [n] "+l"(n)
                      : [a] "l"(a)
                      : "r3", "cc", "memory");
    return cyc () - t0;
  }

  // n x `ldr.w r3, [a, #8]` (32-bit T3).
  __attribute__ ((noinline)) std::uint32_t
  loop_ldr32 (std::uint32_t a, std::uint32_t n)
  {
    std::uint32_t t0 = cyc ();
    __asm__ volatile ("1: ldr.w r3, [%[a], #8]\n"
                      "   subs %[n], %[n], #1\n"
                      "   bne 1b\n"
                      : [n] "+l"(n)
                      : [a] "l"(a)
                      : "r3", "cc", "memory");
    return cyc () - t0;
  }

  // n loads, each `stride` bytes after the previous one.
  __attribute__ ((noinline)) std::uint32_t
  loop_ldr_stride (std::uint32_t a, std::uint32_t n, std::uint32_t stride)
  {
    std::uint32_t t0 = cyc ();
    __asm__ volatile ("1: ldr r3, [%[a]]\n"
                      "   add %[a], %[a], %[s]\n"
                      "   subs %[n], %[n], #1\n"
                      "   bne 1b\n"
                      : [n] "+l"(n), [a] "+l"(a)
                      : [s] "l"(stride)
                      : "r3", "cc", "memory");
    return cyc () - t0;
  }

  // Word copy, 16 bytes per iteration (ldm/stm), len a multiple of 16.
  __attribute__ ((noinline)) void
  copy16 (std::uint32_t dst, std::uint32_t src, std::uint32_t len)
  {
    __asm__ volatile ("1: ldm %[s]!, {r3, r4, r5, r6}\n"
                      "   stm %[d]!, {r3, r4, r5, r6}\n"
                      "   subs %[n], %[n], #16\n"
                      "   bne 1b\n"
                      : [d] "+l"(dst), [s] "+l"(src), [n] "+l"(len)
                      :
                      : "r3", "r4", "r5", "r6", "cc", "memory");
  }

  std::uint32_t
  checksum (std::uint32_t a, std::uint32_t len)
  {
    std::uint32_t c = 0;
    for (std::uint32_t i = 0; i < len; i += 4)
      c = (c << 1 | c >> 31) ^ *reinterpret_cast<volatile std::uint32_t*> (a + i);
    return c;
  }

  constexpr std::uint32_t kMhz = PICO2_SYS_CLK_KHZ / 1000u;

  // Print "name  cycles/op  ns/op".
  void
  row (const char* name, std::uint32_t total, std::uint32_t n)
  {
    const std::uint32_t c10 = (total * 10u + n / 2u) / n;
    const std::uint32_t ns10 = (c10 * 1000u + kMhz / 2u) / kMhz;
    put ("  ");
    put (name);
    unsigned l = 0;
    while (name[l])
      ++l;
    for (; l < 44; ++l)
      put (" ");
    put_d1 (c10, 9);
    put (" cyc ");
    put_d1 (ns10, 10);
    put (" ns");
    flush_line ();
  }

  // Page copy row: one copy of `len` bytes, averaged over `n` copies.
  void
  row_copy (const char* name, std::uint32_t total, std::uint32_t n,
            std::uint32_t len)
  {
    const std::uint32_t c = (total + n / 2u) / n;
    const std::uint32_t us10 = (c * 10u + kMhz / 2u) / kMhz;
    const std::uint32_t mbs10
        = c ? static_cast<std::uint32_t> ((static_cast<std::uint64_t> (len)
                                           * kMhz * 10u)
                                          / c)
            : 0;
    put ("  ");
    put (name);
    unsigned l = 0;
    while (name[l])
      ++l;
    for (; l < 44; ++l)
      put (" ");
    put_u (c, 8);
    put (" cyc ");
    put_d1 (us10, 7);
    put (" us ");
    put_d1 (mbs10, 6);
    put (" MB/s");
    flush_line ();
  }

  void
  mpu_install_trap (void)
  {
    MPU->CTRL = 0;
    __DSB ();
    __ISB ();
    MPU->MAIR0 = 0x44u; // attr 0: normal, non-cacheable
    for (std::uint32_t r = 6; r <= 7; ++r)
      {
        MPU->RNR = r;
        MPU->RBAR = (kWinBase & ~31u) | 1u; // AP=00 (priv rw), XN
        MPU->RLAR = ((kWinBase + kWinSize - 1u) & ~31u) | 1u; // attr 0, EN
      }
    MPU->CTRL = MPU_CTRL_PRIVDEFENA_Msk | MPU_CTRL_ENABLE_Msk;
    SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk;
    __DSB ();
    __ISB ();
  }

  bool
  correctness (std::uint32_t mode)
  {
    g_bench_mode = mode;
    volatile std::uint32_t* w = reinterpret_cast<volatile std::uint32_t*> (
        kWinBase + 2u * kPageSize);
    for (std::uint32_t i = 0; i < 1024u; ++i)
      w[i] = i * 2654435761u + mode;
    std::uint32_t bad = 0;
    for (std::uint32_t i = 0; i < 1024u; ++i)
      if (w[i] != i * 2654435761u + mode)
        ++bad;
    // Also check the frame directly: the data really is in SRAM.
    const pte_t& p = g_pte[2];
    const std::uint32_t* fr
        = reinterpret_cast<const std::uint32_t*> (g_frames[p.frame]);
    for (std::uint32_t i = 0; i < 1024u; ++i)
      if (fr[i] != i * 2654435761u + mode)
        ++bad;
    return bad == 0;
  }
} // namespace

// ---------------------------------------------------------------------------

extern "C" int
main (void)
{
  clocks::init ();
  uart::init ();

  say ("");
  say ("==========================================================");
  say ("  smmu-bench: software MMU costs on the Pi-Zero RP2350B");
  say ("==========================================================");

  put ("clk_sys ");
  put_u (kMhz);
  put (" MHz, image in SRAM, single core, no RTOS");
  flush_line ();

  if (!dwt_enable ())
    {
      say ("DWT has no cycle counter: cannot measure");
      say ("RESULT: FAIL");
      semi_exit (false);
    }

  bool psram_ok = psram::init ();
#if PICO2_SYS_CLK_KHZ > 150000
  {
    constexpr std::uint32_t div = (PICO2_SYS_CLK_KHZ + 74999u) / 75000u;
    std::uint32_t min_des = (50u * PICO2_SYS_CLK_KHZ + 999999u) / 1000000u;
    if (min_des < 6u)
      min_des = 6u;
    if (min_des > 31u)
      min_des = 31u;
    *reinterpret_cast<volatile std::uint32_t*> (0x400d0020u)
        = (0x2u << 28) | (3u << 23) | (1u << 30) | (1u << 8) | (14u << 17)
          | (min_des << 12) | (div & 0xFFu);
    __asm__ volatile ("dsb sy\n\tisb" ::: "memory");
    volatile std::uint32_t* p
        = reinterpret_cast<volatile std::uint32_t*> (kPsramUncached);
    *p = 0xA55A1234u;
    __asm__ volatile ("dmb sy" ::: "memory");
    psram_ok = (*p == 0xA55A1234u);
  }
#endif
  const std::uint32_t m1_timing
      = *reinterpret_cast<volatile std::uint32_t*> (0x400d0020u);
  put ("PSRAM ");
  put (psram_ok ? "ok" : "NOT FOUND");
  put (", QMI M1_TIMING ");
  put_hex (m1_timing);
  put (" (CLKDIV ");
  put_u (m1_timing & 0xFFu);
  put (", SCK ~");
  put_u ((m1_timing & 0xFFu) ? kMhz / (m1_timing & 0xFFu) : 0);
  put (" MHz)");
  flush_line ();

  mpu_install_trap ();
  put ("MPU regions 6+7 over ");
  put_hex (kWinBase);
  put ("..");
  put_hex (kWinBase + kWinSize - 1u);
  put (", MPU_TYPE ");
  put_hex (MPU->TYPE);
  flush_line ();

  // ---- correctness ------------------------------------------------------
  bool pass = true;
  for (std::uint32_t mode = 1; mode <= 2; ++mode)
    {
      const bool ok = correctness (mode);
      put ("correctness, mode ");
      put_u (mode);
      put (ok ? ": PASS" : ": FAIL");
      flush_line ();
      pass = pass && ok;
    }
  put ("faults ");
  put_u (g_faults);
  put (", unsupported ");
  put_u (g_unsupported);
  put (", MMFAR mismatches ");
  put_u (g_mmfar_mismatch);
  put (", segv ");
  put_u (g_segv);
  flush_line ();
  pass = pass && g_unsupported == 0 && g_mmfar_mismatch == 0 && g_segv == 0;

  // ---- per-access costs -------------------------------------------------
  constexpr std::uint32_t kN = 2000u;
  constexpr std::uint32_t kNn = 20000u;
  const std::uint32_t win = kWinBase + 16u; // page 0, resident
  g_bench_mode = 1;
  (void)loop_ldr16 (win, 1); // page it in

  say ("");
  say ("one access (per op, loop overhead included):");
  row ("SRAM ldr (16-bit)", loop_ldr16 (reinterpret_cast<std::uint32_t> (&g_sram_word), kNn), kNn);
  row ("SRAM str (16-bit)", loop_str16 (reinterpret_cast<std::uint32_t> (&g_sram_word), kNn), kNn);

  if (psram_ok)
    {
      (void)loop_ldr16 (kPsramCached, 16);
      row ("PSRAM ldr, XIP cache hit", loop_ldr16 (kPsramCached, kNn), kNn);
      row ("PSRAM ldr, XIP cache miss (4 KB stride)",
           loop_ldr_stride (kPsramCached + 0x100000u, kN, 4096u), kN);
      row ("PSRAM ldr, uncached alias",
           loop_ldr16 (kPsramUncached, kN), kN);
      row ("PSRAM str, uncached alias",
           loop_str16 (kPsramUncached + 64u, kN), kN);
    }

  static const char* const names[3][3] = {
    { "window ldr, trap only (bare)", "window str, trap only (bare)",
      "window ldr.w, trap only (bare)" },
    { "window ldr, emulated", "window str, emulated",
      "window ldr.w, emulated" },
    { "window ldr, emulated + FP save", "window str, emulated + FP save",
      "window ldr.w, emulated + FP save" },
  };
  for (std::uint32_t mode = 0; mode <= 2; ++mode)
    {
      g_bench_mode = mode;
      row (names[mode][0], loop_ldr16 (win, kN), kN);
      row (names[mode][1], loop_str16 (win, kN), kN);
      row (names[mode][2], loop_ldr32 (win, kN), kN);
    }

  g_bench_mode = 2;
  {
    __disable_irq ();
    const std::uint32_t t = loop_ldr16 (win, kN);
    __enable_irq ();
    row ("window ldr, emul + FP, PRIMASK set (HardFault)", t, kN);
  }

  // ---- page copies ------------------------------------------------------
  if (psram_ok)
    {
      say ("");
      say ("page copy (per page, each page a different PSRAM address):");
      constexpr std::uint32_t kCopies = 16u;
      std::uint32_t ok = 0;
      const std::uint32_t sram0 = reinterpret_cast<std::uint32_t> (g_sram_page[0]);
      const std::uint32_t sram1 = reinterpret_cast<std::uint32_t> (g_sram_page[1]);

      for (std::uint32_t i = 0; i < kPageSize; i += 4)
        *reinterpret_cast<std::uint32_t*> (sram0 + i) = i * 0x9E3779B9u;
      const std::uint32_t sum = checksum (sram0, kPageSize);

      static const std::uint32_t lens[2] = { 1024u, 4096u };
      for (std::uint32_t li = 0; li < 2; ++li)
        {
          const std::uint32_t len = lens[li];
          const std::uint32_t sum_len = checksum (sram0, len);
          (void)sum;
          // SRAM -> PSRAM through the uncached alias (true write cost).
          std::uint32_t t = 0;
          for (std::uint32_t k = 0; k < kCopies; ++k)
            {
              const std::uint32_t dst = kPsramUncached + 0x200000u + li * 0x100000u + k * 0x10000u;
              const std::uint32_t t0 = cyc ();
              copy16 (dst, sram0, len);
              t += cyc () - t0;
            }
          row_copy (li ? "4 KB SRAM -> PSRAM (uncached)" : "1 KB SRAM -> PSRAM (uncached)", t, kCopies, len);

          // PSRAM -> SRAM through the cached alias, cold lines.
          t = 0;
          for (std::uint32_t k = 0; k < kCopies; ++k)
            {
              const std::uint32_t src = kPsramCached + 0x200000u + li * 0x100000u + k * 0x10000u;
              const std::uint32_t t0 = cyc ();
              copy16 (sram1, src, len);
              t += cyc () - t0;
              if (checksum (sram1, len) == sum_len)
                ++ok;
            }
          row_copy (li ? "4 KB PSRAM -> SRAM (cached, cold)" : "1 KB PSRAM -> SRAM (cached, cold)", t, kCopies, len);

          // PSRAM -> SRAM through the uncached alias.
          t = 0;
          for (std::uint32_t k = 0; k < kCopies; ++k)
            {
              const std::uint32_t src = kPsramUncached + 0x200000u + li * 0x100000u + k * 0x10000u;
              const std::uint32_t t0 = cyc ();
              copy16 (sram1, src, len);
              t += cyc () - t0;
              if (checksum (sram1, len) == sum_len)
                ++ok;
            }
          row_copy (li ? "4 KB PSRAM -> SRAM (uncached)" : "1 KB PSRAM -> SRAM (uncached)", t, kCopies, len);

          // SRAM -> PSRAM through the cached alias (the write-back to PSRAM
          // happens later, when the lines are evicted: not all of it is
          // counted here).
          t = 0;
          for (std::uint32_t k = 0; k < kCopies; ++k)
            {
              const std::uint32_t dst = kPsramCached + 0x400000u + li * 0x100000u + k * 0x10000u;
              const std::uint32_t t0 = cyc ();
              copy16 (dst, sram0, len);
              t += cyc () - t0;
            }
          row_copy (li ? "4 KB SRAM -> PSRAM (cached, lazy)" : "1 KB SRAM -> PSRAM (cached, lazy)", t, kCopies, len);

          // SRAM -> SRAM, the reference.
          t = 0;
          for (std::uint32_t k = 0; k < kCopies; ++k)
            {
              const std::uint32_t t0 = cyc ();
              copy16 (sram1, sram0, len);
              t += cyc () - t0;
            }
          row_copy (li ? "4 KB SRAM -> SRAM" : "1 KB SRAM -> SRAM", t, kCopies, len);
        }
      put ("PSRAM copies verified: ");
      put_u (ok);
      put ("/");
      put_u (2u * 2u * kCopies);
      flush_line ();
      pass = pass && ok == 2u * 2u * kCopies;
    }
  else
    {
      pass = false;
    }

  say ("");
  say (pass ? "RESULT: PASS" : "RESULT: FAIL");
  uart::flush ();
  semi_exit (pass);
}
