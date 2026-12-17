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

/* Fast 32-bit RP2350 DMA copy (falls back to memcpy if unaligned or <64 B). */
void tlb_mem_copy_fast (void* dst, const void* src, uint32_t size);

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

/* -------------------------------------------------------------------------
 * 2-tier swap backend (PSRAM fast tier, 6.5 MB by default + 1 GB microSD cold tier)
 * ------------------------------------------------------------------------- */

typedef struct tlb_tiered_stats
{
  uint32_t fast_reads;
  uint32_t fast_writes;
  uint32_t slow_reads;
  uint32_t slow_writes;
  uint32_t fast_bytes;
  uint32_t slow_bytes;
} tlb_tiered_stats_t;

typedef struct tlb_tiered_be_ctx
{
  const tlb_backend_t* fast;
  const tlb_backend_t* slow;
  uint32_t             fast_size;
  uint32_t             slow_size;
  tlb_tiered_stats_t   stats;
} tlb_tiered_be_ctx_t;

int tlb_backend_tiered_init (tlb_backend_t* be, tlb_tiered_be_ctx_t* ctx,
                             const tlb_backend_t* fast,
                             const tlb_backend_t* slow);

#ifdef __cplusplus
}
#endif

#endif /* TLB_SMMU_BACKEND_H_ */
