/*
 * smmu-backend-memory.c - a backing store in memory the CPU addresses
 * directly: SRAM, or a memory-mapped external RAM or flash.
 */

#include <smmu/smmu.h>

static void
copy16 (uint8_t* d, const uint8_t* s, uint32_t len)
{
  /* Word copies, 16 bytes per step, when both sides allow it. */
  if ((((uintptr_t)d | (uintptr_t)s | len) & 15u) == 0)
    {
      uint32_t* dw = (uint32_t*)d;
      const volatile uint32_t* sw = (const volatile uint32_t*)s;
      for (uint32_t n = len / 16u; n; --n)
        {
          uint32_t a = sw[0], b = sw[1], c = sw[2], e = sw[3];
          dw[0] = a;
          dw[1] = b;
          dw[2] = c;
          dw[3] = e;
          dw += 4;
          sw += 4;
        }
      return;
    }
  while (len--)
    *d++ = *s++;
}

static int
mem_read (const smmu_backend_t* be, uint32_t off, void* dst, uint32_t len)
{
  if (off > be->size || len > be->size - off)
    return SMMU_E_IO;
  copy16 ((uint8_t*)dst, (const uint8_t*)be->ctx + off, len);
  return SMMU_OK;
}

static int
mem_write (const smmu_backend_t* be, uint32_t off, const void* src,
           uint32_t len)
{
  if ((be->flags & SMMU_BE_READONLY) || off > be->size
      || len > be->size - off)
    return SMMU_E_IO;
  copy16 ((uint8_t*)be->ctx + off, (const uint8_t*)src, len);
  return SMMU_OK;
}

void
smmu_backend_memory_init (smmu_backend_t* be, void* base, uint32_t size,
                          uint32_t flags)
{
  be->read = mem_read;
  be->write = mem_write;
  be->ctx = base;
  be->size = size;
  be->flags = flags | SMMU_BE_MEMORY;
}
