/*
 * backend_memory.c - direct RAM / QSPI PSRAM page backend for tlb_smmu.
 *
 * On RP2350 hardware builds (ARM Cortex-M33 & Hazard3 RISC-V), aligned 4 KB
 * page copies use RP2350 DMA (32-bit unthrottled burst; channel 0 for Core 0,
 * 1 for Core 1: both may copy at once, tlb_prepare_l) to avoid
 * CPU load/store & XIP-flash bus contention on QMI.
 */

#include <tlb_smmu/backend.h>

#include <stdint.h>
#include <string.h>

#if defined(HW_BUILD)

#define RP2350_RESETS_RESET      (*(volatile uint32_t*)0x40020000u)
#define RP2350_RESETS_RESET_DONE (*(volatile uint32_t*)0x40020008u)
#define RP2350_RESET_DMA_BIT     (1u << 2)

#define RP2350_SIO_CPUID         (*(volatile uint32_t*)0xD0000000u)
#define RP2350_DMA_CH_BASE       (0x50000000u + 0x40u * (RP2350_SIO_CPUID & 1u))
#define RP2350_DMA_READ(ch)      (*(volatile uint32_t*)(ch + 0x00u))
#define RP2350_DMA_WRITE(ch)     (*(volatile uint32_t*)(ch + 0x04u))
#define RP2350_DMA_COUNT(ch)     (*(volatile uint32_t*)(ch + 0x08u))
#define RP2350_DMA_CTRL_TRIG(ch) (*(volatile uint32_t*)(ch + 0x0Cu))

/* RP2350 DMA_CH0_CTRL_TRIG bitfields (verified against pico-sdk rp2350/dma.h):
 *   EN=0, HIGH_PRIORITY=1, DATA_SIZE=3:2 (2=32-bit), INCR_READ=4,
 *   INCR_WRITE=6, CHAIN_TO=16:13 (itself: no chain), TREQ_SEL=22:17 (63=FORCE),
 *   IRQ_QUIET=23, BUSY=26. */
#define RP2350_DMA_CTRL_MEM32(ch)                                                 \
  ((1u << 0) | (1u << 1) | (2u << 2) | (1u << 4) | (1u << 6) | (((ch) & 0x40u) << 7) \
   | (63u << 17) | (1u << 23))
#define RP2350_DMA_CTRL_BUSY (1u << 26)

static uint8_t g_dma_ready = 0u;

static inline void
dma_mb (void)
{
#if defined(__riscv)
  __asm__ volatile ("fence iorw, iorw" ::: "memory");
#else
  __asm__ volatile ("dsb sy" ::: "memory");
#endif
}

static void
dma_ensure_init (void)
{
  if (g_dma_ready)
    return;
  RP2350_RESETS_RESET &= ~RP2350_RESET_DMA_BIT;
  while ((RP2350_RESETS_RESET_DONE & RP2350_RESET_DMA_BIT) == 0u)
    {
    }
  g_dma_ready = 1u;
}

void
tlb_mem_copy_fast (void* dst, const void* src, uint32_t size)
{
  uintptr_t d = (uintptr_t)dst;
  uintptr_t s = (uintptr_t)src;
  if (size >= 64u && ((d | s | size) & 3u) == 0u)
    {
      const uint32_t ch = RP2350_DMA_CH_BASE;
      dma_ensure_init ();
      dma_mb ();
      while ((RP2350_DMA_CTRL_TRIG (ch) & RP2350_DMA_CTRL_BUSY) != 0u)
        {
        }
      RP2350_DMA_READ (ch)      = (uint32_t)s;
      RP2350_DMA_WRITE (ch)     = (uint32_t)d;
      RP2350_DMA_COUNT (ch)     = size >> 2;
      RP2350_DMA_CTRL_TRIG (ch) = RP2350_DMA_CTRL_MEM32 (ch);
      while ((RP2350_DMA_CTRL_TRIG (ch) & RP2350_DMA_CTRL_BUSY) != 0u)
        {
        }
      dma_mb ();
      return;
    }
  memcpy (dst, src, size);
}

#else /* !HW_BUILD */

void
tlb_mem_copy_fast (void* dst, const void* src, uint32_t size)
{
  memcpy (dst, src, size);
}

#endif /* HW_BUILD */

static int
mem_read_page (void* ctx, uint32_t offset, void* dst, uint32_t size)
{
  const tlb_mem_be_ctx_t* c = (const tlb_mem_be_ctx_t*)ctx;
  if (!c || !c->base || offset > c->size || size > c->size - offset)
    return TLB_E_INVAL;
  tlb_mem_copy_fast (dst, c->base + offset, size);
  return TLB_OK;
}

static int
mem_write_page (void* ctx, uint32_t offset, const void* src, uint32_t size)
{
  tlb_mem_be_ctx_t* c = (tlb_mem_be_ctx_t*)ctx;
  if (!c || !c->base || offset > c->size || size > c->size - offset)
    return TLB_E_INVAL;
  tlb_mem_copy_fast (c->base + offset, src, size);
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
