/*
 * backend.h - built-in storage and swap backends for tlb_smmu:
 *   - Memory / PSRAM direct backend (8 MB QSPI PSRAM on RP2350B)
 *   - Bare-metal SPI1 25 MHz microSD SDHC/SDXC backend (up to 1 GB MBR 0x82 swap)
 */

#ifndef TLB_SMMU_BACKEND_H_
#define TLB_SMMU_BACKEND_H_

#include <tlb_smmu/tlb_smmu.h>

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Direct memory / PSRAM backend
 * ------------------------------------------------------------------------- */

typedef struct tlb_mem_be_ctx
{
  uint8_t* base;
  uint32_t size;
} tlb_mem_be_ctx_t;

int tlb_backend_memory_init (tlb_backend_t* be, tlb_mem_be_ctx_t* ctx,
                             void* base, uint32_t size, bool read_only);

/* -------------------------------------------------------------------------
 * RP2350 SPI1 microSD SDHC/SDXC backend (MBR Partition 2 type 0x82)
 * ------------------------------------------------------------------------- */

typedef struct tlb_sd_info
{
  uint32_t total_sectors;
  uint32_t swap_lba;
  uint32_t swap_sectors;
  uint32_t swap_bytes;
  uint32_t spi_hz;
  uint8_t  is_sdhc;
  uint8_t  part_type;
  uint8_t  ready;
} tlb_sd_info_t;

typedef struct tlb_sd_stats
{
  uint32_t read_pages;
  uint32_t write_pages;
  uint32_t errors;
} tlb_sd_stats_t;

typedef struct tlb_sd_be_ctx
{
  uint32_t base_lba;
  uint32_t size_bytes;
} tlb_sd_be_ctx_t;

int  tlb_sd_init (tlb_sd_info_t* out, uint32_t max_swap_bytes);
int  tlb_sd_clean_swap (const tlb_sd_info_t* info);
int  tlb_sd_read_sectors (uint32_t lba, uint32_t count, void* dst);
int  tlb_sd_write_sectors (uint32_t lba, uint32_t count, const void* src);
void tlb_sd_stats_get (tlb_sd_stats_t* out);
void tlb_sd_stats_reset (void);

int  tlb_backend_sdcard_init (tlb_backend_t* be, tlb_sd_be_ctx_t* ctx,
                              uint32_t base_lba, uint32_t size_bytes,
                              uint32_t flags);

#ifdef __cplusplus
}
#endif

#endif /* TLB_SMMU_BACKEND_H_ */
