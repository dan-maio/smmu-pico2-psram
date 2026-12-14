/*
 * sdcard.h - Bare-metal RP2350B SPI1 microSD (SDHC/SDXC) driver and smmu
 *            swap/persistent backend for the Waveshare RP2350-PiZero.
 *
 * Waveshare RP2350-PiZero onboard microSD (TF) slot wiring:
 *   GPIO 30 : SDIO_SCK  / SPI1_SCK
 *   GPIO 31 : SDIO_CMD  / SPI1_TX  (MOSI)
 *   GPIO 40 : SDIO_D0   / SPI1_RX  (MISO)
 *   GPIO 41 : SDIO_D1   (pull-up in SPI mode)
 *   GPIO 42 : SDIO_D2   (pull-up in SPI mode)
 *   GPIO 43 : SDIO_D3   / SD_CS    (software GPIO CS)
 */

#ifndef RP2350_PIZERO_SDSWAP_SDCARD_H_
#define RP2350_PIZERO_SDSWAP_SDCARD_H_

#include <smmu/smmu.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define SMMU_SD_MAX_SWAP_BYTES (1u << 30) /* 1024 MiB = 1 GB max */

typedef struct sd_info
{
  uint32_t total_sectors; /* 512-byte sectors on card */
  uint32_t capacity_mib;
  uint32_t spi_hz;        /* actual SPI1 clock after ramp-up */
  bool sdhc;              /* true = SDHC/SDXC block addressing */
  /* Auto-discovered MBR swap partition (type 0x82): */
  bool has_swap_part;
  uint8_t swap_part_idx;  /* 1..4 */
  uint32_t swap_lba;      /* start LBA (512-byte sectors) */
  uint32_t swap_sectors;  /* sectors in partition */
  uint32_t swap_bytes;    /* clamped to <= 1 GB, page-aligned */
} sd_info_t;

typedef struct sd_be_ctx
{
  uint32_t base_lba; /* starting 512-byte sector on SD card */
  uint32_t sectors;  /* length in 512-byte sectors */
  uint32_t reads;
  uint32_t writes;
  uint32_t io_errors;
} sd_be_ctx_t;

/* Initialize SPI1 + microSD card and parse MBR sector 0.
 * Returns 0 on success, negative error code on failure. */
int sd_init (sd_info_t* info);

/* Read/write `count` contiguous 512-byte sectors starting at `lba`. */
int sd_read_sectors (uint32_t lba, uint32_t count, void* dst);
int sd_write_sectors (uint32_t lba, uint32_t count, const void* src);

/* Turn off the GP5 SD activity LED when I/O bursts complete. */
void sd_activity_led_off (void);

/* Clean start + persistent-tail headers of the SD swap partition before
 * starting a new app (zeroes first 64 KB and last 64 KB of Partition 2). */
int sd_clean_swap (const sd_info_t* info);

/* Wrap an LBA range [base_lba, base_lba + size/512) as an smmu_backend_t.
 * size must be a multiple of 4096 and <= SMMU_SD_MAX_SWAP_BYTES (1 GB). */
int smmu_backend_sdcard_init (smmu_backend_t* be, sd_be_ctx_t* ctx,
                              uint32_t base_lba, uint32_t size,
                              uint32_t flags);

#ifdef __cplusplus
}
#endif

#endif /* RP2350_PIZERO_SDSWAP_SDCARD_H_ */
