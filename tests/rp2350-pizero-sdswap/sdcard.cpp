/*
 * sdcard.cpp - Bare-metal RP2350B SPI1 (PL022) microSD SDHC/SDXC driver
 *              and smmu block backend for Waveshare RP2350-PiZero.
 *
 * No pico-sdk dependency; drives RP2350B SPI1, IO_BANK0, PADS_BANK0, RESETS,
 * and SIO directly. Supports multi-block CMD18/CMD25 transfers so every 4 KB
 * smmu page moves as a single 8-sector SD transaction.
 */

#include "sdcard.h"

#include <bsp/led.hpp>
#include <bsp/rp2350.hpp>

#include <cstdint>
#include <cstring>

extern "C"
{
  void aprintf (const char* fmt, ...);
  uint32_t app_cycles (void);
  uint32_t app_cpu_hz (void);
}

#ifndef SD_SPI_MHZ
#define SD_SPI_MHZ 25
#endif

namespace
{
  using rp2350::reg;

  /* Waveshare RP2350-PiZero TF/microSD slot pins. */
  constexpr uint32_t kPinSck = 30u;  /* SPI1_SCK  (AF1) */
  constexpr uint32_t kPinMosi = 31u; /* SPI1_TX   (AF1) */
  constexpr uint32_t kPinMiso = 40u; /* SPI1_RX   (AF1) */
  constexpr uint32_t kPinD1 = 41u;   /* pull-up in SPI mode */
  constexpr uint32_t kPinD2 = 42u;   /* pull-up in SPI mode */
  constexpr uint32_t kPinCs = 43u;   /* SIO GPIO output (CS) */

  /* RP2350B peripheral addresses & reset bits. */
  constexpr uint32_t kSpi1Base = 0x40088000u;
  constexpr uint32_t kResetIoBank0 = 1u << 6;
  constexpr uint32_t kResetPadsBank0 = 1u << 9;
  constexpr uint32_t kResetSpi1 = 1u << 19;

  /* PL022 SSP register offsets. */
  constexpr uint32_t kSspCr0 = 0x00u;
  constexpr uint32_t kSspCr1 = 0x04u;
  constexpr uint32_t kSspDr = 0x08u;
  constexpr uint32_t kSspSr = 0x0Cu;
  constexpr uint32_t kSspCpsr = 0x10u;

  constexpr uint32_t kSrTfe = 1u << 0;
  constexpr uint32_t kSrTnf = 1u << 1;
  constexpr uint32_t kSrRne = 1u << 2;
  constexpr uint32_t kSrBsy = 1u << 4;

  /* GPIO / pad control bits. */
  constexpr uint32_t kFuncSpi = 1u;
  constexpr uint32_t kFuncSio = 5u;
  constexpr uint32_t kPadIso = 1u << 8;
  constexpr uint32_t kPadIe = 1u << 6;
  constexpr uint32_t kPadDrive8mA = 2u << 4;
  constexpr uint32_t kPadPue = 1u << 3;
  constexpr uint32_t kPadPde = 1u << 2;
  constexpr uint32_t kPadSchmitt = 1u << 1;
  constexpr uint32_t kPadSlewFast = 1u << 0;

  bool g_sdhc = false;
  bool g_led_phase = true;
  uint32_t g_led_last_cyc = 0;

  /* Flash GP5 LED strictly during active SD-card transfers (~20 Hz flicker on
   * sustained bursts, immediate flash on single ops, ALWAYS OFF when idle!). */
  void
  sd_led_begin (void)
  {
    uint32_t now = app_cycles ();
    uint32_t period = app_cpu_hz () / 40u; /* toggle every 25 ms -> 20 Hz */
    if ((now - g_led_last_cyc) > period * 4u)
      {
        g_led_phase = true;
        g_led_last_cyc = now;
      }
    else if ((now - g_led_last_cyc) >= period)
      {
        g_led_phase = !g_led_phase;
        g_led_last_cyc = now;
      }
    if (g_led_phase)
      led::on ();
    else
      led::off ();
  }

  void
  sd_led_idle (void)
  {
    led::off ();
  }

  inline void
  sio_set_bit (uint32_t base_reg, uint32_t pin)
  {
    reg (base_reg + ((pin >= 32u) ? 4u : 0u)) = 1u << (pin & 31u);
  }

  inline void
  cs_high (void)
  {
    sio_set_bit (rp2350::SIO_GPIO_OUT_SET, kPinCs);
  }

  inline void
  cs_low (void)
  {
    sio_set_bit (rp2350::SIO_GPIO_OUT_CLR, kPinCs);
  }

  void
  delay_us (uint32_t us)
  {
    uint32_t start = app_cycles ();
    uint32_t ticks = static_cast<uint32_t> (
        (static_cast<uint64_t> (app_cpu_hz ()) * us) / 1000000u);
    while ((app_cycles () - start) < ticks)
      {
      }
  }

  void
  unreset_block (uint32_t mask)
  {
    reg (rp2350::RESETS_BASE + 0x00u) &= ~mask;
    while ((reg (rp2350::RESETS_BASE + 0x08u) & mask) != mask)
      {
      }
  }

  void
  gpio_config (uint32_t pin, uint32_t func, uint32_t pad_flags)
  {
    volatile uint32_t& pad = reg (rp2350::PADS_BANK0_BASE + 0x04u + pin * 4u);
    pad = (pad & ~(kPadIso | kPadPue | kPadPde | (3u << 4) | kPadSlewFast))
          | pad_flags;
    volatile uint32_t& ctrl = reg (rp2350::IO_BANK0_BASE + pin * 8u + 4u);
    ctrl = (ctrl & ~0x1Fu) | func;
  }

  uint32_t
  spi1_set_baud (uint32_t target_hz)
  {
    uint32_t clk = app_cpu_hz ();
    uint32_t prescale = 2u;
    uint32_t postdiv = 1u;

    /* Find smallest even prescale (2..254) and postdiv (1..256) such that
     * clk / (prescale * postdiv) <= target_hz. */
    for (prescale = 2u; prescale <= 254u; prescale += 2u)
      {
        uint32_t need = (clk + target_hz * prescale - 1u)
                        / (target_hz * prescale);
        if (need <= 256u)
          {
            postdiv = need < 1u ? 1u : need;
            break;
          }
      }
    if (prescale > 254u)
      {
        prescale = 254u;
        postdiv = 256u;
      }

    /* Wait until idle before changing clock. */
    while (reg (kSpi1Base + kSspSr) & kSrBsy)
      {
      }
    reg (kSpi1Base + kSspCr1) = 0u; /* disable SSP */
    reg (kSpi1Base + kSspCpsr) = prescale;
    reg (kSpi1Base + kSspCr0)
        = ((postdiv - 1u) << 8) | 0x07u; /* Mode 0, 8-bit */
    reg (kSpi1Base + kSspCr1) = 1u << 1; /* SSE = 1, Master */
    /* Drain any stale RX bytes. */
    while (reg (kSpi1Base + kSspSr) & kSrRne)
      {
        uint32_t sink = reg (kSpi1Base + kSspDr);
        (void)sink;
      }

    return clk / (prescale * postdiv);
  }

  inline uint8_t
  spi_xfer (uint8_t b)
  {
    while ((reg (kSpi1Base + kSspSr) & kSrTnf) == 0u)
      {
      }
    reg (kSpi1Base + kSspDr) = b;
    while ((reg (kSpi1Base + kSspSr) & kSrRne) == 0u)
      {
      }
    return static_cast<uint8_t> (reg (kSpi1Base + kSspDr));
  }

  /* Pipelined 512-byte read keeping the 8-deep PL022 FIFOs saturated. */
  void
  spi_read_block (uint8_t* dst, uint32_t len)
  {
    uint32_t tx_left = len;
    uint32_t rx_left = len;
    while (rx_left != 0u)
      {
        uint32_t sr = reg (kSpi1Base + kSspSr);
        if (tx_left != 0u && (sr & kSrTnf) && (tx_left + 4u >= rx_left))
          {
            reg (kSpi1Base + kSspDr) = 0xFFu;
            tx_left--;
          }
        if (sr & kSrRne)
          {
            *dst++ = static_cast<uint8_t> (reg (kSpi1Base + kSspDr));
            rx_left--;
          }
      }
  }

  /* Pipelined 512-byte write keeping the 8-deep PL022 FIFOs saturated. */
  void
  spi_write_block (const uint8_t* src, uint32_t len)
  {
    uint32_t tx_left = len;
    uint32_t rx_left = len;
    while (rx_left != 0u)
      {
        uint32_t sr = reg (kSpi1Base + kSspSr);
        if (tx_left != 0u && (sr & kSrTnf) && (tx_left + 4u >= rx_left))
          {
            reg (kSpi1Base + kSspDr) = *src++;
            tx_left--;
          }
        if (sr & kSrRne)
          {
            uint32_t sink = reg (kSpi1Base + kSspDr);
            (void)sink;
            rx_left--;
          }
      }
  }

  bool
  sd_wait_ready (uint32_t timeout_ms)
  {
    uint32_t start = app_cycles ();
    uint32_t limit = static_cast<uint32_t> (
        (static_cast<uint64_t> (app_cpu_hz ()) * timeout_ms) / 1000u);
    do
      {
        if (spi_xfer (0xFFu) == 0xFFu)
          return true;
      }
    while ((app_cycles () - start) < limit);
    return false;
  }

  void
  sd_deselect (void)
  {
    cs_high ();
    (void)spi_xfer (0xFFu);
  }

  bool
  sd_select (void)
  {
    cs_low ();
    (void)spi_xfer (0xFFu);
    if (sd_wait_ready (500u))
      return true;
    sd_deselect ();
    return false;
  }

  uint8_t
  sd_send_cmd (uint8_t cmd, uint32_t arg, uint8_t crc)
  {
    if (cmd != 0u && cmd != 12u)
      {
        if (!sd_wait_ready (500u))
          return 0xFFu;
      }
    spi_xfer (static_cast<uint8_t> (0x40u | cmd));
    spi_xfer (static_cast<uint8_t> (arg >> 24));
    spi_xfer (static_cast<uint8_t> (arg >> 16));
    spi_xfer (static_cast<uint8_t> (arg >> 8));
    spi_xfer (static_cast<uint8_t> (arg));
    spi_xfer (crc);

    if (cmd == 12u)
      (void)spi_xfer (0xFFu); /* skip stuff byte for CMD12 */

    for (unsigned i = 0; i < 16u; ++i)
      {
        uint8_t r = spi_xfer (0xFFu);
        if ((r & 0x80u) == 0u)
          return r;
      }
    return 0xFFu;
  }

  bool
  sd_recv_data_packet (uint8_t* dst, uint32_t len)
  {
    uint32_t start = app_cycles ();
    uint32_t limit = static_cast<uint32_t> (
        (static_cast<uint64_t> (app_cpu_hz ()) * 250u) / 1000u);
    uint8_t tok;
    do
      {
        tok = spi_xfer (0xFFu);
        if (tok != 0xFFu)
          break;
      }
    while ((app_cycles () - start) < limit);
    if (tok != 0xFEu)
      return false;

    spi_read_block (dst, len);
    (void)spi_xfer (0xFFu); /* CRC hi */
    (void)spi_xfer (0xFFu); /* CRC lo */
    return true;
  }

  bool
  sd_send_data_packet (const uint8_t* src, uint8_t token)
  {
    if (!sd_wait_ready (500u))
      return false;
    spi_xfer (token);
    if (token == 0xFDu) /* STOP_TRAN */
      return true;
    spi_write_block (src, 512u);
    spi_xfer (0xFFu); /* dummy CRC */
    spi_xfer (0xFFu);
    uint8_t resp = spi_xfer (0xFFu);
    return (resp & 0x1Fu) == 0x05u;
  }

  inline uint32_t
  le32 (const uint8_t* p)
  {
    return static_cast<uint32_t> (p[0]) | (static_cast<uint32_t> (p[1]) << 8)
           | (static_cast<uint32_t> (p[2]) << 16)
           | (static_cast<uint32_t> (p[3]) << 24);
  }

  int
  sd_be_read (const smmu_backend_t* be, uint32_t offset, void* dst,
              uint32_t len)
  {
    sd_be_ctx_t* c = static_cast<sd_be_ctx_t*> (be->ctx);
    if ((offset & 511u) || (len & 511u) || offset > be->size
        || len > be->size - offset)
      return SMMU_E_INVAL;
    uint32_t lba = c->base_lba + (offset >> 9);
    uint32_t cnt = len >> 9;
    int r = sd_read_sectors (lba, cnt, dst);
    if (r != 0)
      {
        /* Retry once on transient SPI/card glitch. */
        r = sd_read_sectors (lba, cnt, dst);
      }
    if (r != 0)
      {
        c->io_errors++;
        return SMMU_E_IO;
      }
    c->reads++;
    return SMMU_OK;
  }

  int
  sd_be_write (const smmu_backend_t* be, uint32_t offset, const void* src,
               uint32_t len)
  {
    sd_be_ctx_t* c = static_cast<sd_be_ctx_t*> (be->ctx);
    if ((offset & 511u) || (len & 511u) || offset > be->size
        || len > be->size - offset)
      return SMMU_E_INVAL;
    uint32_t lba = c->base_lba + (offset >> 9);
    uint32_t cnt = len >> 9;
    int r = sd_write_sectors (lba, cnt, src);
    if (r != 0)
      {
        r = sd_write_sectors (lba, cnt, src);
      }
    if (r != 0)
      {
        c->io_errors++;
        return SMMU_E_IO;
      }
    c->writes++;
    return SMMU_OK;
  }
} // namespace

extern "C"
{
  int
  sd_read_sectors (uint32_t lba, uint32_t count, void* dst)
  {
    if (count == 0u || dst == nullptr)
      return -1;
    sd_led_begin ();
    uint32_t addr = g_sdhc ? lba : (lba << 9);
    uint8_t* p = static_cast<uint8_t*> (dst);

    if (!sd_select ())
      {
        sd_led_idle ();
        return -2;
      }

    bool ok = true;
    if (count == 1u)
      {
        if (sd_send_cmd (17u, addr, 0xFFu) != 0u
            || !sd_recv_data_packet (p, 512u))
          ok = false;
      }
    else
      {
        if (sd_send_cmd (18u, addr, 0xFFu) != 0u)
          ok = false;
        else
          {
            for (uint32_t i = 0; i < count; ++i)
              {
                if (!sd_recv_data_packet (p + i * 512u, 512u))
                  {
                    ok = false;
                    break;
                  }
              }
            (void)sd_send_cmd (12u, 0u, 0xFFu);
            (void)sd_wait_ready (200u);
          }
      }

    sd_deselect ();
    sd_led_idle ();
    return ok ? 0 : -3;
  }

  int
  sd_write_sectors (uint32_t lba, uint32_t count, const void* src)
  {
    if (count == 0u || src == nullptr)
      return -1;
    sd_led_begin ();
    uint32_t addr = g_sdhc ? lba : (lba << 9);
    const uint8_t* p = static_cast<const uint8_t*> (src);

    if (!sd_select ())
      {
        sd_led_idle ();
        return -2;
      }

    bool ok = true;
    if (count == 1u)
      {
        if (sd_send_cmd (24u, addr, 0xFFu) != 0u
            || !sd_send_data_packet (p, 0xFEu) || !sd_wait_ready (500u))
          ok = false;
      }
    else
      {
        if (sd_send_cmd (25u, addr, 0xFFu) != 0u)
          ok = false;
        else
          {
            for (uint32_t i = 0; i < count; ++i)
              {
                if (!sd_send_data_packet (p + i * 512u, 0xFCu))
                  {
                    ok = false;
                    break;
                  }
              }
            if (!sd_send_data_packet (nullptr, 0xFDu))
              ok = false;
            (void)spi_xfer (0xFFu);
            if (!sd_wait_ready (500u))
              ok = false;
          }
      }

    sd_deselect ();
    sd_led_idle ();
    return ok ? 0 : -3;
  }

  int
  sd_init (sd_info_t* info)
  {
    if (info == nullptr)
      return -1;
    std::memset (info, 0, sizeof *info);
    g_sdhc = false;

    unreset_block (kResetIoBank0 | kResetPadsBank0 | kResetSpi1);

    /* Configure Waveshare RP2350-PiZero TF slot pins for SPI1 mode. */
    gpio_config (kPinSck, kFuncSpi,
                 kPadIe | kPadDrive8mA | kPadSlewFast | kPadSchmitt);
    gpio_config (kPinMosi, kFuncSpi,
                 kPadIe | kPadDrive8mA | kPadPue | kPadSlewFast | kPadSchmitt);
    gpio_config (kPinMiso, kFuncSpi, kPadIe | kPadPue | kPadSchmitt);
    gpio_config (kPinD1, kFuncSio, kPadIe | kPadPue | kPadSchmitt);
    gpio_config (kPinD2, kFuncSio, kPadIe | kPadPue | kPadSchmitt);
    gpio_config (kPinCs, kFuncSio,
                 kPadIe | kPadDrive8mA | kPadPue | kPadSlewFast | kPadSchmitt);

    cs_high ();
    sio_set_bit (rp2350::SIO_GPIO_OE_SET, kPinCs);

    /* Start at <= 400 kHz for SD card power-up & identification. */
    (void)spi1_set_baud (300000u);
    delay_us (5000u);

    /* >= 74 clock pulses with CS high and MOSI high. */
    cs_high ();
    for (unsigned i = 0; i < 16u; ++i)
      (void)spi_xfer (0xFFu);

    /* CMD0: reset to idle SPI mode. */
    uint8_t r1 = 0xFFu;
    for (unsigned tries = 0; tries < 10u; ++tries)
      {
        cs_low ();
        (void)spi_xfer (0xFFu);
        r1 = sd_send_cmd (0u, 0u, 0x95u);
        sd_deselect ();
        if (r1 == 0x01u)
          break;
        delay_us (10000u);
      }
    if (r1 != 0x01u)
      return -10;

    /* CMD8: check SD v2.0 voltage range + check pattern 0x1AA. */
    cs_low ();
    r1 = sd_send_cmd (8u, 0x000001AAu, 0x87u);
    uint8_t r7[4] = { 0 };
    if (r1 == 0x01u)
      {
        for (unsigned i = 0; i < 4u; ++i)
          r7[i] = spi_xfer (0xFFu);
      }
    sd_deselect ();
    if (r1 != 0x01u || r7[2] != 0x01u || r7[3] != 0xAAu)
      return -11;

    /* ACMD41 (HCS=1): wait up to 1.5 s for card ready. */
    uint32_t t0 = app_cycles ();
    uint32_t tlim = static_cast<uint32_t> (
        (static_cast<uint64_t> (app_cpu_hz ()) * 1500u) / 1000u);
    r1 = 0xFFu;
    while ((app_cycles () - t0) < tlim)
      {
        cs_low ();
        r1 = sd_send_cmd (55u, 0u, 0x65u);
        sd_deselect ();
        if (r1 > 0x01u)
          continue;

        cs_low ();
        r1 = sd_send_cmd (41u, 0x40000000u, 0x77u);
        sd_deselect ();
        if (r1 == 0x00u)
          break;
        delay_us (2000u);
      }
    if (r1 != 0x00u)
      return -12;

    /* CMD58: read OCR to verify CCS (SDHC/SDXC block addressing). */
    cs_low ();
    r1 = sd_send_cmd (58u, 0u, 0xFDu);
    uint8_t ocr[4] = { 0 };
    if (r1 == 0x00u)
      {
        for (unsigned i = 0; i < 4u; ++i)
          ocr[i] = spi_xfer (0xFFu);
      }
    sd_deselect ();
    if (r1 != 0x00u)
      return -13;
    g_sdhc = (ocr[0] & 0x40u) != 0u;
    info->sdhc = g_sdhc;

    /* CMD9: read 16-byte CSD to compute card capacity. */
    uint8_t csd[16] = { 0 };
    if (sd_select ())
      {
        if (sd_send_cmd (9u, 0u, 0xFFu) == 0u
            && sd_recv_data_packet (csd, 16u))
          {
            if ((csd[0] >> 6) == 1u) /* CSD v2.0 (SDHC/SDXC) */
              {
                uint32_t c_size = (static_cast<uint32_t> (csd[7] & 0x3Fu) << 16)
                                  | (static_cast<uint32_t> (csd[8]) << 8)
                                  | static_cast<uint32_t> (csd[9]);
                info->total_sectors = (c_size + 1u) * 1024u;
                info->capacity_mib = (c_size + 1u) / 2u;
              }
          }
        sd_deselect ();
      }

    /* Ramp SPI1 up to high-speed data transfer clock. */
    info->spi_hz = spi1_set_baud (static_cast<uint32_t> (SD_SPI_MHZ) * 1000000u);

    /* Read MBR sector 0 and auto-discover Partition type 0x82 (raw swap). */
    uint8_t mbr[512];
    if (sd_read_sectors (0u, 1u, mbr) != 0)
      return -14;

    if (mbr[510] == 0x55u && mbr[511] == 0xAAu)
      {
        for (unsigned i = 0; i < 4u; ++i)
          {
            const uint8_t* e = &mbr[446u + i * 16u];
            uint8_t ptype = e[4];
            uint32_t lba = le32 (e + 8);
            uint32_t secs = le32 (e + 12);
            if (ptype == 0u || secs == 0u)
              continue;
            aprintf ("  MBR part %u: type 0x%02x, LBA %lu, %lu MiB\n", i + 1u,
                     (unsigned)ptype, (unsigned long)lba,
                     (unsigned long)(secs / 2048u));
            if (ptype == 0x82u && !info->has_swap_part)
              {
                info->has_swap_part = true;
                info->swap_part_idx = static_cast<uint8_t> (i + 1u);
                info->swap_lba = lba;
                info->swap_sectors = secs;
                uint64_t bytes = static_cast<uint64_t> (secs) * 512ull;
                if (bytes > SMMU_SD_MAX_SWAP_BYTES)
                  bytes = SMMU_SD_MAX_SWAP_BYTES;
                /* Align down to 4 KB pages. */
                info->swap_bytes = static_cast<uint32_t> (bytes & ~4095ull);
              }
          }
      }

    return 0;
  }

  void
  sd_activity_led_off (void)
  {
    sd_led_idle ();
  }

  int
  sd_clean_swap (const sd_info_t* info)
  {
    if (info == nullptr || !info->has_swap_part || info->swap_bytes < (128u << 10))
      return -1;
    static const uint8_t zero4k[4096] = { 0 };
    /* Wipe first 64 KB (16 pages) and last 64 KB (persistent area) of Part 2. */
    for (uint32_t p = 0; p < 16u; ++p)
      {
        if (sd_write_sectors (info->swap_lba + p * 8u, 8u, zero4k) != 0)
          return -2;
      }
    uint32_t tail_lba = info->swap_lba + ((info->swap_bytes - (64u << 10)) >> 9);
    for (uint32_t p = 0; p < 16u; ++p)
      {
        if (sd_write_sectors (tail_lba + p * 8u, 8u, zero4k) != 0)
          return -3;
      }
    sd_led_idle ();
    return 0;
  }

  int
  smmu_backend_sdcard_init (smmu_backend_t* be, sd_be_ctx_t* ctx,
                            uint32_t base_lba, uint32_t size, uint32_t flags)
  {
    if (be == nullptr || ctx == nullptr || size == 0u || (size & 4095u) != 0u
        || size > SMMU_SD_MAX_SWAP_BYTES)
      return SMMU_E_INVAL;
    std::memset (ctx, 0, sizeof *ctx);
    ctx->base_lba = base_lba;
    ctx->sectors = size >> 9;

    be->read = sd_be_read;
    be->write = sd_be_write;
    be->ctx = ctx;
    be->size = size;
    be->flags = flags;
    return SMMU_OK;
  }
}
