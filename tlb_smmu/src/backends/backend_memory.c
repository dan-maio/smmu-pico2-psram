/*
 * backend_memory.c - direct RAM / QSPI PSRAM page backend for tlb_smmu.
 */

#include <tlb_smmu/backend.h>

#include <string.h>

static int
mem_read_page (void* ctx, uint32_t offset, void* dst, uint32_t size)
{
  const tlb_mem_be_ctx_t* c = (const tlb_mem_be_ctx_t*)ctx;
  if (!c || !c->base || offset > c->size || size > c->size - offset)
    return TLB_E_INVAL;
  memcpy (dst, c->base + offset, size);
  return TLB_OK;
}

static int
mem_write_page (void* ctx, uint32_t offset, const void* src, uint32_t size)
{
  tlb_mem_be_ctx_t* c = (tlb_mem_be_ctx_t*)ctx;
  if (!c || !c->base || offset > c->size || size > c->size - offset)
    return TLB_E_INVAL;
  memcpy (c->base + offset, src, size);
  return TLB_OK;
}

int
tlb_backend_memory_init (tlb_backend_t* be, tlb_mem_be_ctx_t* ctx, void* base,
                         uint32_t size, bool read_only)
{
  if (!be || !ctx || !base || size == 0u)
    return TLB_E_INVAL;
  ctx->base      = (uint8_t*)base;
  ctx->size      = size;
  be->read_page  = mem_read_page;
  be->write_page = read_only ? NULL : mem_write_page;
  be->ctx        = ctx;
  be->size       = size;
  be->flags      = 0u;
  return TLB_OK;
}
