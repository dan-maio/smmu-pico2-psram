/*
 * flash_rp2350.cpp -- RAM-resident QSPI flash writer for both RP2350 ISAs.
 *
 * The pico-sdk's RP2350 sequence (hardware_flash/flash.c), adapted to this
 * project: one mu_flash_run() performs any number of erases and page
 * programs between one XIP exit and re-entry.
 *
 *   IRQ off; clean the XIP cache (pending PSRAM writes); save the QSPI
 *   pads, QMI M0 timing and the M1 (CS1, PSRAM) registers;
 *   connect_internal_flash; flash_exit_xip; erase/program...;
 *   flash_flush_cache; re-enter XIP with the boot ROM's XIP setup stub
 *   (a copy of boot RAM) or flash_enter_cmd_xip; restore pads, M0 timing
 *   (our clock's divider) and M1; IRQ back.
 *
 * Between exit_xip and the re-entry nothing may come from flash or PSRAM:
 * these functions live in .data.ramfunc (SRAM on both linker scripts),
 * call only the ROM, the stub copy and inline code, and keep their state
 * in SRAM. The caller keeps the other core away from flash/PSRAM.
 */

#include <tlb_smmu/flash_rp2350.h>

#include <cstdint>

#define RAMFUNC __attribute__ ((noinline, section (".data.ramfunc"), used))
#define RAMDATA __attribute__ ((section (".data.ramfunc.d")))

namespace
{
  constexpr std::uint32_t QMI_BASE = 0x400d0000u;
  constexpr std::uint32_t QMI_DIRECT_CSR = QMI_BASE + 0x00u;
  constexpr std::uint32_t QMI_DIRECT_TX = QMI_BASE + 0x04u;
  constexpr std::uint32_t QMI_DIRECT_RX = QMI_BASE + 0x08u;
  constexpr std::uint32_t CSR_EN = 1u << 0, CSR_BUSY = 1u << 1,
                          CSR_ASSERT_CS0N = 1u << 2, CSR_TXFULL = 1u << 10,
                          CSR_RXEMPTY = 1u << 16, CSR_CLKDIV_LSB = 22u;
  constexpr std::uint32_t QMI_M0_TIMING = QMI_BASE + 0x0cu;
  constexpr std::uint32_t QMI_M1_TIMING = QMI_BASE + 0x20u;
  constexpr std::uint32_t QMI_M1_RFMT = QMI_BASE + 0x24u;
  constexpr std::uint32_t QMI_M1_RCMD = QMI_BASE + 0x28u;
  constexpr std::uint32_t QMI_M1_WFMT = QMI_BASE + 0x2cu;
  constexpr std::uint32_t QMI_M1_WCMD = QMI_BASE + 0x30u;
  constexpr std::uint32_t PADS_QSPI_IO = 0x40040000u + 0x04u;
  constexpr std::uint32_t XIP_MAINTENANCE = 0x18000000u;
  constexpr std::uint32_t XIP_SPACE = 0x04000000u;
  constexpr std::uint32_t XIP_CACHE_SIZE = 16u * 1024u;
  constexpr std::uint32_t XIP_CACHE_LINE = 8u;
  constexpr std::uint32_t OP_INVALIDATE_SET_WAY = 0u, OP_CLEAN_SET_WAY = 1u;
  constexpr std::uint32_t BOOTRAM_BASE = 0x400e0000u;
  constexpr unsigned STUB_WORDS = 64;

  constexpr std::uint32_t
  rom_code (char a, char b)
  {
    return static_cast<std::uint32_t> (a)
           | (static_cast<std::uint32_t> (b) << 8);
  }

  using lookup_fn = void* (*) (std::uint32_t code, std::uint32_t mask);
  using void_fn = void (*) (void);
  using erase_fn = void (*) (std::uint32_t, std::size_t, std::uint32_t,
                             std::uint8_t);
  using program_fn = void (*) (std::uint32_t, const std::uint8_t*,
                               std::size_t);

  __attribute__ ((always_inline)) inline volatile std::uint32_t&
  reg (std::uint32_t a)
  {
    return *reinterpret_cast<volatile std::uint32_t*> (a);
  }

#if defined(__riscv)
  constexpr std::uint32_t ROM_LOOKUP_ENTRY = 0x7dfcu - 2u;
  constexpr std::uint32_t RT_FLAG_FUNC = 0x0001u; /* FUNC_RISCV */
#else
  constexpr std::uint32_t ROM_LOOKUP_ENTRY = 0x16u;
  constexpr std::uint32_t RT_FLAG_FUNC = 0x0004u; /* FUNC_ARM_SEC */
#endif

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"
  __attribute__ ((always_inline)) inline void*
  rom_func (std::uint32_t code)
  {
    const auto lookup = reinterpret_cast<lookup_fn> (static_cast<std::uintptr_t> (
        *reinterpret_cast<const volatile std::uint16_t*> (ROM_LOOKUP_ENTRY)));
    return lookup (code, RT_FLAG_FUNC);
  }
#pragma GCC diagnostic pop

  __attribute__ ((always_inline)) inline std::uint32_t
  irq_off (void)
  {
    std::uint32_t s;
#if defined(__riscv)
    __asm__ volatile ("csrrci %0, mstatus, 8" : "=r"(s)::"memory");
#else
    __asm__ volatile ("mrs %0, primask\n cpsid i" : "=r"(s)::"memory");
#endif
    return s;
  }

  __attribute__ ((always_inline)) inline void
  irq_restore (std::uint32_t s)
  {
#if defined(__riscv)
    if (s & 8u)
      __asm__ volatile ("csrsi mstatus, 8" ::: "memory");
#else
    __asm__ volatile ("msr primask, %0" ::"r"(s) : "memory");
#endif
  }

  __attribute__ ((always_inline)) inline void
  barrier (void)
  {
#if defined(__riscv)
    __asm__ volatile ("fence iorw, iorw\n fence.i" ::: "memory");
#else
    __asm__ volatile ("dsb sy\n isb" ::: "memory");
#endif
  }

  /* Clean (op 1) or invalidate (op 0) every line of the 16 KB XIP cache. */
  __attribute__ ((always_inline)) inline void
  cache_maintain (std::uint32_t op)
  {
    for (std::uint32_t off = XIP_SPACE - XIP_CACHE_SIZE; off < XIP_SPACE;
         off += XIP_CACHE_LINE)
      *reinterpret_cast<volatile std::uint8_t*> (XIP_MAINTENANCE + off + op)
          = 0;
    barrier ();
  }

  struct saved
  {
    std::uint32_t pads[6];
    std::uint32_t m0_timing;
    std::uint32_t m1[5];
  };

  std::uint32_t g_stub[STUB_WORDS] RAMDATA __attribute__ ((aligned (4)));
  std::uint32_t g_stub_state RAMDATA; /* 0 unread, 1 valid, 2 empty */
  saved g_saved RAMDATA;

  __attribute__ ((always_inline)) inline void
  stub_copyout (void)
  {
    if (g_stub_state != 0u)
      return;
    std::uint32_t any = 0;
    for (unsigned i = 0; i < STUB_WORDS; ++i)
      {
        g_stub[i] = reg (BOOTRAM_BASE + 4u * i);
        any |= g_stub[i];
      }
    barrier ();
    g_stub_state = (any != 0u) ? 1u : 2u;
  }

  __attribute__ ((always_inline)) inline void
  save_state (void)
  {
    for (unsigned i = 0; i < 6; ++i)
      g_saved.pads[i] = reg (PADS_QSPI_IO + 4u * i);
    g_saved.m0_timing = reg (QMI_M0_TIMING);
    g_saved.m1[0] = reg (QMI_M1_TIMING);
    g_saved.m1[1] = reg (QMI_M1_RFMT);
    g_saved.m1[2] = reg (QMI_M1_RCMD);
    g_saved.m1[3] = reg (QMI_M1_WFMT);
    g_saved.m1[4] = reg (QMI_M1_WCMD);
  }

  __attribute__ ((always_inline)) inline void
  restore_state (void)
  {
    for (unsigned i = 0; i < 6; ++i)
      reg (PADS_QSPI_IO + 4u * i) = g_saved.pads[i];
    /* Keep the read format the re-entry set, with our clock's divider. */
    reg (QMI_M0_TIMING) = g_saved.m0_timing;
    /* CS1 (PSRAM): the ROM reset the QMI registers at exit_xip without
     * touching the device (no CS1 in FLASH_DEVINFO): the old config is
     * still right. */
    reg (QMI_M1_TIMING) = g_saved.m1[0];
    reg (QMI_M1_RFMT) = g_saved.m1[1];
    reg (QMI_M1_RCMD) = g_saved.m1[2];
    reg (QMI_M1_WFMT) = g_saved.m1[3];
    reg (QMI_M1_WCMD) = g_saved.m1[4];
    barrier ();
  }

  __attribute__ ((always_inline)) inline void
  xip_reenter (void_fn enter_cmd_xip)
  {
    if (g_stub_state == 1u)
      {
#if defined(__riscv)
        reinterpret_cast<void_fn> (
            reinterpret_cast<std::uintptr_t> (g_stub)) ();
#else
        /* Thumb code in the boot RAM stub copy. */
        reinterpret_cast<void_fn> (
            reinterpret_cast<std::uintptr_t> (g_stub) + 1u) ();
#endif
        mu_flash_xip_via_stub = 1u;
      }
    else
      {
        enter_cmd_xip ();
        mu_flash_xip_via_stub = 0u;
      }
  }
} // namespace

extern "C"
{
  volatile std::uint32_t mu_flash_xip_via_stub RAMDATA;

  RAMFUNC void
  mu_flash_run (const struct mu_flash_op* ops, std::uint32_t n)
  {
    const auto connect
        = reinterpret_cast<void_fn> (rom_func (rom_code ('I', 'F')));
    const auto exit_xip
        = reinterpret_cast<void_fn> (rom_func (rom_code ('E', 'X')));
    const auto erase = reinterpret_cast<erase_fn> (rom_func (rom_code ('R', 'E')));
    const auto program
        = reinterpret_cast<program_fn> (rom_func (rom_code ('R', 'P')));
    const auto flush
        = reinterpret_cast<void_fn> (rom_func (rom_code ('F', 'C')));
    const auto enter
        = reinterpret_cast<void_fn> (rom_func (rom_code ('C', 'X')));

    const std::uint32_t s = irq_off ();
#if !defined(__riscv)
    /* The boot ROM's flash functions use the RP2350 RCP (CP7). */
    *reinterpret_cast<volatile std::uint32_t*> (0xe000ed88u) |= 0x0000c000u;
#endif
    stub_copyout ();
    cache_maintain (OP_CLEAN_SET_WAY);
    save_state ();
    barrier ();
    connect ();
    exit_xip ();
    for (std::uint32_t i = 0; i < n; ++i)
      {
        if (ops[i].data == nullptr)
          erase (ops[i].offset, ops[i].len, 0x10000u, 0xd8u);
        else
          program (ops[i].offset, ops[i].data, ops[i].len);
      }
    flush (); /* also releases the ROM's CSn force */
    xip_reenter (enter);
    restore_state ();
    irq_restore (s);
  }

  RAMFUNC void
  mu_flash_cmd (const std::uint8_t* tx, std::uint8_t* rx, std::uint32_t n)
  {
    const auto connect
        = reinterpret_cast<void_fn> (rom_func (rom_code ('I', 'F')));
    const auto exit_xip
        = reinterpret_cast<void_fn> (rom_func (rom_code ('E', 'X')));
    const auto flush
        = reinterpret_cast<void_fn> (rom_func (rom_code ('F', 'C')));
    const auto enter
        = reinterpret_cast<void_fn> (rom_func (rom_code ('C', 'X')));

    const std::uint32_t s = irq_off ();
#if !defined(__riscv)
    *reinterpret_cast<volatile std::uint32_t*> (0xe000ed88u) |= 0x0000c000u;
#endif
    stub_copyout ();
    cache_maintain (OP_CLEAN_SET_WAY);
    save_state ();
    barrier ();
    connect ();
    exit_xip ();
    /* The QMI's direct mode, CS0 held low for the whole command (as the
     * pico-sdk's flash_do_cmd on the RP2350): a slow clock, wait for the
     * last XIP transfer's cooldown, then one byte out per byte in. */
    reg (QMI_DIRECT_CSR) = (30u << CSR_CLKDIV_LSB) | CSR_EN;
    while (reg (QMI_DIRECT_CSR) & CSR_BUSY)
      ;
    reg (QMI_DIRECT_CSR) |= CSR_ASSERT_CS0N;
    std::uint32_t txn = n, rxn = n;
    while (txn != 0u || rxn != 0u)
      {
        const std::uint32_t csr = reg (QMI_DIRECT_CSR);
        if (txn != 0u && (csr & CSR_TXFULL) == 0u)
          {
            reg (QMI_DIRECT_TX) = *tx++;
            --txn;
          }
        if (rxn != 0u && (csr & CSR_RXEMPTY) == 0u)
          {
            *rx++ = static_cast<std::uint8_t> (reg (QMI_DIRECT_RX));
            --rxn;
          }
      }
    reg (QMI_DIRECT_CSR) &= ~(CSR_ASSERT_CS0N | CSR_EN);
    flush ();
    xip_reenter (enter);
    restore_state ();
    irq_restore (s);
  }

  RAMFUNC void
  mu_flash_xip_flush (void)
  {
    const std::uint32_t s = irq_off ();
    cache_maintain (OP_CLEAN_SET_WAY);
    cache_maintain (OP_INVALIDATE_SET_WAY);
    irq_restore (s);
  }
}