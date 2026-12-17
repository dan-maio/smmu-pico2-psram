/*
 * flash_rp2350.h - RAM-resident QSPI flash writer for the RP2350.
 *
 * One call, mu_flash_run(), performs a list of erases and page programs in
 * one XIP-off transaction: the boot ROM's flash functions, the QMI/PSRAM
 * state saved and restored around them, and the boot RAM XIP stub used to
 * come back. Everything the call touches while XIP is off (the operation
 * list, the data, the code) must be in SRAM.
 *
 * Offsets are byte offsets from the 16 MB flash's XIP base 0x10000000.
 * An operation with data == NULL erases [offset, offset + len), both
 * 4 KB aligned; otherwise it programs len bytes (a multiple of 256) from
 * data at offset (256-byte aligned). The caller must keep the other core
 * away from flash and PSRAM for the whole call (see the OS's flash_op()).
 */

#ifndef TLB_SMMU_FLASH_RP2350_H_
#define TLB_SMMU_FLASH_RP2350_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MU_FLASH_XIP_BASE 0x10000000u
#define MU_FLASH_SECTOR   4096u
#define MU_FLASH_PAGE     256u

struct mu_flash_op
{
  uint32_t       offset; /* from 0x10000000 */
  uint32_t       len;
  const uint8_t* data;   /* NULL: erase; else program from SRAM */
};

/* Erase/program all ops in order, in one XIP-off transaction. */
void mu_flash_run (const struct mu_flash_op* ops, uint32_t n);

/* Send one SPI command of n bytes to the flash (tx, from SRAM) and keep the
 * n bytes clocked back (rx, in SRAM), in one XIP-off transaction; e.g.
 * tx = { 0x9F, 0, 0, 0 }: rx[1..3] = the JEDEC id. Same rules as
 * mu_flash_run(). */
void mu_flash_cmd (const uint8_t* tx, uint8_t* rx, uint32_t n);

/* Clean and invalidate the XIP cache (after writing flash). */
void mu_flash_xip_flush (void);

/* Non-zero when the last transaction re-entered XIP through the boot ROM's
 * XIP setup stub copied from boot RAM (0: flash_enter_cmd_xip). */
extern volatile uint32_t mu_flash_xip_via_stub;

#ifdef __cplusplus
}
#endif

#endif /* TLB_SMMU_FLASH_RP2350_H_ */