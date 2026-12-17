/*
 * backend_tiered.c - 2-tier swap backend for tlb_smmu:
 *                    Tier 1 (fast): QSPI PSRAM, the port's size (rp2350: 5.5 MB on the ARM root,
 *                                   slots 0 .. 1,407; 6.5 MB on the RISC-V root, 0 .. 1,663; ~130 us)
 *                    Tier 2 (cold): 1 GB microSD swap (the slots after them, to 262,143)
 *
 * Paired with tlb_config_t::fast_swap_slots so tlb_core always allocates from
 * the fast PSRAM tier first and spills to microSD only when all of the PSRAM
 * swap slots are occupied. Zero SRAM metadata and zero microSD wear for any
 * working set that fits the PSRAM tier.
 */

#include <tlb_smmu/backend.h>

#include <string.h>

static int
tiered_read_page (void* vctx, uint32_t offset, void* dst, uint32_t size)
{
  tlb_tiered_be_ctx_t* ctx = (tlb_tiered_be_ctx_t*)vctx;
  if (!ctx || !dst || size == 0u)
    return TLB_E_INVAL;

  if (ctx->fast && offset < ctx->fast_size)
    {
      if (offset + size > ctx->fast_size)
        return TLB_E_INVAL;
      int rc = ctx->fast->read_page (ctx->fast->ctx, offset, dst, size);
      if (rc == TLB_OK)
        ctx->stats.fast_reads++;
      return rc;
    }

  if (ctx->slow && offset >= ctx->fast_size)
    {
      uint32_t soff = offset - ctx->fast_size;
      if (soff + size > ctx->slow_size)
        return TLB_E_INVAL;
      int rc = ctx->slow->read_page (ctx->slow->ctx, soff, dst, size);
      if (rc == TLB_OK)
        ctx->stats.slow_reads++;
      return rc;
    }

  return TLB_E_IO;
}

static int
tiered_write_page (void* vctx, uint32_t offset, const void* src, uint32_t size)
{
  tlb_tiered_be_ctx_t* ctx = (tlb_tiered_be_ctx_t*)vctx;
  if (!ctx || !src || size == 0u)
    return TLB_E_INVAL;

  if (ctx->fast && offset < ctx->fast_size)
    {
      if (offset + size > ctx->fast_size)
        return TLB_E_INVAL;
      int rc = ctx->fast->write_page (ctx->fast->ctx, offset, src, size);
      if (rc == TLB_OK)
        ctx->stats.fast_writes++;
      return rc;
    }

  if (ctx->slow && offset >= ctx->fast_size)
    {
      uint32_t soff = offset - ctx->fast_size;
      if (soff + size > ctx->slow_size)
        return TLB_E_INVAL;
      int rc = ctx->slow->write_page (ctx->slow->ctx, soff, src, size);
      if (rc == TLB_OK)
        ctx->stats.slow_writes++;
      return rc;
    }

  return TLB_E_IO;
}

int
tlb_backend_tiered_init (tlb_backend_t* be, tlb_tiered_be_ctx_t* ctx,
                         const tlb_backend_t* fast, const tlb_backend_t* slow)
{
  if (!be || !ctx || (!fast && !slow))
    return TLB_E_INVAL;

  memset (ctx, 0, sizeof (*ctx));
  ctx->fast      = fast;
  ctx->slow      = slow;
  ctx->fast_size = fast ? (fast->size & ~TLB_PAGE_MASK) : 0u;
  ctx->slow_size = slow ? (slow->size & ~TLB_PAGE_MASK) : 0u;

  /* Cap combined capacity to the swap bitmap maximum (TLB_MAX_SWAP_SLOTS). */
  uint32_t max_bytes = TLB_MAX_SWAP_SLOTS * TLB_PAGE_SIZE;
  if (ctx->fast_size > max_bytes)
    ctx->fast_size = max_bytes;
  if (ctx->slow_size > max_bytes - ctx->fast_size)
    ctx->slow_size = max_bytes - ctx->fast_size;

  ctx->stats.fast_bytes = ctx->fast_size;
  ctx->stats.slow_bytes = ctx->slow_size;

  be->read_page  = tiered_read_page;
  be->write_page = tiered_write_page;
  be->ctx        = ctx;
  be->size       = ctx->fast_size + ctx->slow_size;
  be->flags      = (slow ? slow->flags : 0u);
  return TLB_OK;
}
