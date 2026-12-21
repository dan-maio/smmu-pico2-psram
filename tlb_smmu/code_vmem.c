/*
 * code_vmem.c - portable executable-code arena/page cache core.
 *
 * See tlb_smmu/include/tlb_smmu/code_vmem.h for the contract.  No hardware
 * registers, OS calls or allocator are used here: the port supplies the
 * executable arena address, descriptors, staging buffer and callbacks.
 */
#include <tlb_smmu/code_vmem.h>

#include <string.h>

uint16_t
code_vmem_trap_halfword (uint8_t isa)
{
  return isa == CODE_VMEM_ISA_ARM ? 0xDE00u : 0x0000u;
}

static int
vm_ok (const code_vmem_t* vm)
{
  return vm != NULL && vm->magic == CODE_VMEM_MAGIC && vm->pages != NULL
         && vm->staging != NULL && vm->page_count != 0u
         && vm->ops.read_page != NULL && vm->ops.install_page != NULL;
}

static void
fill_trap_pattern (uint8_t isa, void* dst)
{
  uint8_t* p = (uint8_t*)dst;
  const uint16_t hw = code_vmem_trap_halfword (isa);
  for (uint32_t i = 0u; i < CODE_VMEM_PAGE_SIZE; i += 2u)
    {
      p[i]     = (uint8_t) (hw & 0xFFu);
      p[i + 1] = (uint8_t) ((hw >> 8) & 0xFFu);
    }
}

static void
state_sub (code_vmem_t* vm, uint8_t state)
{
  switch (state)
    {
    case CODE_PAGE_FREE:
      if (vm->free_pages != 0u)
        vm->free_pages--;
      break;
    case CODE_PAGE_STUBBED:
      if (vm->stubbed_pages != 0u)
        vm->stubbed_pages--;
      break;
    case CODE_PAGE_LOADING:
      if (vm->loading_pages != 0u)
        vm->loading_pages--;
      break;
    case CODE_PAGE_RESIDENT:
      if (vm->resident_pages != 0u)
        vm->resident_pages--;
      break;
    case CODE_PAGE_FAULTED:
      if (vm->faulted_pages != 0u)
        vm->faulted_pages--;
      break;
    default:
      break;
    }
}

static void
state_add (code_vmem_t* vm, uint8_t state)
{
  switch (state)
    {
    case CODE_PAGE_FREE:
      vm->free_pages++;
      break;
    case CODE_PAGE_STUBBED:
      vm->stubbed_pages++;
      break;
    case CODE_PAGE_LOADING:
      vm->loading_pages++;
      break;
    case CODE_PAGE_RESIDENT:
      vm->resident_pages++;
      break;
    case CODE_PAGE_FAULTED:
      vm->faulted_pages++;
      break;
    default:
      break;
    }
}

static void
set_state (code_vmem_t* vm, code_page_t* page, uint8_t state)
{
  if (page->state == state)
    return;
  state_sub (vm, page->state);
  page->state = state;
  state_add (vm, state);
}

static int
write_stub_page (code_vmem_t* vm, uint32_t index, uint8_t isa)
{
  fill_trap_pattern (isa, vm->staging);
  const uintptr_t addr = vm->base
                         + (uintptr_t)index * (uintptr_t) CODE_VMEM_PAGE_SIZE;
  if (vm->ops.install_page (vm->ctx, addr, vm->staging, CODE_VMEM_PAGE_SIZE)
      != 0)
    return CODE_VMEM_E_IO;
  if (vm->ops.verify_page != NULL
      && vm->ops.verify_page (vm->ctx, addr, vm->staging, CODE_VMEM_PAGE_SIZE)
             != 0)
    return CODE_VMEM_E_VERIFY;
  return CODE_VMEM_OK;
}

static int
span_lookup (const code_vmem_t* vm, uint16_t owner, uint32_t* first,
             uint32_t* count)
{
  uint32_t start = 0u;
  uint32_t n     = 0u;
  int      found = 0;
  for (uint32_t i = 0u; i < vm->page_count; ++i)
    if (vm->pages[i].state != CODE_PAGE_FREE && vm->pages[i].owner == owner)
      {
        if (!found)
          {
            start = i;
            found = 1;
          }
        n++;
      }
  if (!found || n == 0u)
    return CODE_VMEM_E_NOTFOUND;
  /* The allocation is contiguous and span_page must be 0..n-1. */
  if (start + n > vm->page_count)
    return CODE_VMEM_E_INVAL;
  for (uint32_t j = 0u; j < n; ++j)
    if (vm->pages[start + j].state == CODE_PAGE_FREE
        || vm->pages[start + j].owner != owner
        || vm->pages[start + j].span_page != (uint16_t)j)
      return CODE_VMEM_E_INVAL;
  *first = start;
  *count = n;
  return CODE_VMEM_OK;
}

int
code_vmem_init (code_vmem_t* vm, uintptr_t base, uint32_t page_count,
                code_page_t* pages, uint8_t isa, void* staging,
                const code_vmem_ops_t* ops, void* ctx)
{
  if (vm == NULL)
    return CODE_VMEM_E_INVAL;
  memset (vm, 0, sizeof *vm);
  if (base == 0u || (base & (CODE_VMEM_PAGE_SIZE - 1u)) != 0u
      || page_count == 0u || page_count > 0xFFFFu || pages == NULL
      || staging == NULL || ops == NULL || ops->read_page == NULL
      || ops->install_page == NULL
      || (isa != CODE_VMEM_ISA_ARM && isa != CODE_VMEM_ISA_RISCV))
    return CODE_VMEM_E_INVAL;

  vm->magic       = CODE_VMEM_MAGIC;
  vm->base        = base;
  vm->page_count  = page_count;
  vm->pages       = pages;
  vm->isa         = isa;
  vm->staging     = staging;
  vm->ops         = *ops;
  vm->ctx         = ctx;
  vm->free_pages  = page_count;
  for (uint32_t i = 0u; i < page_count; ++i)
    {
      memset (&pages[i], 0, sizeof pages[i]);
      pages[i].state = CODE_PAGE_FREE;
    }
  return CODE_VMEM_OK;
}

static int
alloc_span_at (code_vmem_t* vm, uint16_t owner, uint32_t start,
               uint32_t page_count, uint32_t backing_base, uint8_t isa,
               uintptr_t* out_base)
{
  if (isa != CODE_VMEM_ISA_ARM && isa != CODE_VMEM_ISA_RISCV)
    return CODE_VMEM_E_INVAL;
  for (uint32_t j = 0u; j < page_count; ++j)
    if (vm->pages[start + j].state != CODE_PAGE_FREE)
      return CODE_VMEM_E_NOSPACE;

  /* Fill the complete span with trap markers before exposing its base. */
  for (uint32_t j = 0u; j < page_count; ++j)
    {
      const int rc = write_stub_page (vm, start + j, isa);
      if (rc != CODE_VMEM_OK)
        return rc;
    }

  for (uint32_t j = 0u; j < page_count; ++j)
    {
      code_page_t* p = &vm->pages[start + j];
      p->backing_ref = backing_base + j;
      p->owner       = owner;
      p->span_page   = (uint16_t)j;
      p->flags       = 0u;
      p->last_used   = 0u;
      p->isa         = isa;
      p->reserved    = 0u;
      set_state (vm, p, CODE_PAGE_STUBBED);
    }
  vm->alloc_spans++;
  *out_base = vm->base
              + (uintptr_t)start * (uintptr_t) CODE_VMEM_PAGE_SIZE;
  return CODE_VMEM_OK;
}

int
code_vmem_alloc_span (code_vmem_t* vm, uint16_t owner, uint32_t page_count,
                      uint32_t backing_base, uintptr_t* out_base)
{
  if (!vm_ok (vm))
    return CODE_VMEM_E_INVAL;
  return code_vmem_alloc_span_isa (vm, owner, page_count, backing_base,
                                   vm->isa, out_base);
}

int
code_vmem_alloc_span_isa (code_vmem_t* vm, uint16_t owner, uint32_t page_count,
                          uint32_t backing_base, uint8_t isa,
                          uintptr_t* out_base)
{
  if (!vm_ok (vm) || owner == 0u || page_count == 0u || out_base == NULL
      || page_count > vm->page_count
      || (isa != CODE_VMEM_ISA_ARM && isa != CODE_VMEM_ISA_RISCV))
    return CODE_VMEM_E_INVAL;

  for (uint32_t i = 0u; i < vm->page_count; ++i)
    if (vm->pages[i].state != CODE_PAGE_FREE && vm->pages[i].owner == owner)
      return CODE_VMEM_E_EXISTS;

  uint32_t start = 0u;
  uint32_t run   = 0u;
  int      found = 0;
  for (uint32_t i = 0u; i < vm->page_count; ++i)
    {
      if (vm->pages[i].state == CODE_PAGE_FREE)
        {
          if (run == 0u)
            start = i;
          run++;
          if (run == page_count)
            {
              found = 1;
              break;
            }
        }
      else
        run = 0u;
    }
  if (!found)
    return CODE_VMEM_E_NOSPACE;

  return alloc_span_at (vm, owner, start, page_count, backing_base, isa,
                        out_base);
}

int
code_vmem_alloc_span_at (code_vmem_t* vm, uint16_t owner, uintptr_t base,
                         uint32_t page_count, uint32_t backing_base,
                         uintptr_t* out_base)
{
  if (!vm_ok (vm))
    return CODE_VMEM_E_INVAL;
  return code_vmem_alloc_span_at_isa (vm, owner, base, page_count,
                                      backing_base, vm->isa, out_base);
}

int
code_vmem_alloc_span_at_isa (code_vmem_t* vm, uint16_t owner, uintptr_t base,
                             uint32_t page_count, uint32_t backing_base,
                             uint8_t isa, uintptr_t* out_base)
{
  if (!vm_ok (vm) || owner == 0u || page_count == 0u || out_base == NULL
      || page_count > vm->page_count || base < vm->base
      || (base & (CODE_VMEM_PAGE_SIZE - 1u)) != 0u
      || (isa != CODE_VMEM_ISA_ARM && isa != CODE_VMEM_ISA_RISCV))
    return CODE_VMEM_E_INVAL;
  const uintptr_t offset = base - vm->base;
  if (offset / CODE_VMEM_PAGE_SIZE >= vm->page_count
      || page_count > vm->page_count - (uint32_t) (offset / CODE_VMEM_PAGE_SIZE))
    return CODE_VMEM_E_INVAL;

  for (uint32_t i = 0u; i < vm->page_count; ++i)
    if (vm->pages[i].state != CODE_PAGE_FREE && vm->pages[i].owner == owner)
      return CODE_VMEM_E_EXISTS;

  return alloc_span_at (vm, owner,
                        (uint32_t) (offset / CODE_VMEM_PAGE_SIZE), page_count,
                        backing_base, isa, out_base);
}

int
code_vmem_mark_resident (code_vmem_t* vm, uint16_t owner,
                         uint32_t span_page)
{
  if (!vm_ok (vm) || owner == 0u)
    return CODE_VMEM_E_INVAL;
  uint32_t first = 0u;
  uint32_t count = 0u;
  const int rc   = span_lookup (vm, owner, &first, &count);
  if (rc != CODE_VMEM_OK)
    return rc;
  if (span_page >= count)
    return CODE_VMEM_E_INVAL;
  code_page_t* p = &vm->pages[first + span_page];
  if (p->state != CODE_PAGE_STUBBED)
    return CODE_VMEM_E_INVAL;
  p->flags |= CODE_PAGE_FLAG_PINNED;
  p->last_used = (uint16_t) ++vm->clock;
  set_state (vm, p, CODE_PAGE_RESIDENT);
  return CODE_VMEM_OK;
}

int
code_vmem_remap_pages (code_vmem_t* vm, uint16_t owner,
                       uint32_t first_span_page, uint32_t slot_pages,
                       uint32_t used_pages, uint32_t backing_base, uint8_t isa)
{
  if (!vm_ok (vm) || owner == 0u || slot_pages == 0u
      || used_pages > slot_pages
      || (isa != CODE_VMEM_ISA_ARM && isa != CODE_VMEM_ISA_RISCV))
    return CODE_VMEM_E_INVAL;
  uint32_t first = 0u;
  uint32_t count = 0u;
  const int rc   = span_lookup (vm, owner, &first, &count);
  if (rc != CODE_VMEM_OK)
    return rc;
  if (first_span_page >= count || slot_pages > count - first_span_page)
    return CODE_VMEM_E_INVAL;
  for (uint32_t j = 0u; j < slot_pages; ++j)
    if (vm->pages[first + first_span_page + j].state == CODE_PAGE_LOADING)
      return CODE_VMEM_E_BUSY;

  /* Stub the old image before changing descriptors, so a failure cannot
   * leave executable bytes where the page table now says STUBBED.  If a
   * later stub write fails, pages already overwritten must not keep their
   * old RESIDENT/PINNED descriptors: mark them FAULTED with no backing so
   * execution fails closed instead of running a mismatched image. */
  for (uint32_t j = 0u; j < slot_pages; ++j)
    {
      const int wr = write_stub_page (vm, first + first_span_page + j, isa);
      if (wr != CODE_VMEM_OK)
        {
          for (uint32_t k = 0u; k < j; ++k)
            {
              code_page_t* q = &vm->pages[first + first_span_page + k];
              q->backing_ref = 0u;
              q->flags       = 0u;
              q->last_used   = 0u;
              q->isa         = isa;
              q->reserved    = 0u;
              set_state (vm, q, CODE_PAGE_FAULTED);
            }
          return wr;
        }
    }
  for (uint32_t j = 0u; j < slot_pages; ++j)
    {
      code_page_t* p = &vm->pages[first + first_span_page + j];
      p->backing_ref = (j < used_pages) ? backing_base + j : 0u;
      p->flags       = 0u;
      p->last_used   = 0u;
      p->isa         = isa;
      p->reserved    = 0u;
      set_state (vm, p, CODE_PAGE_STUBBED);
    }
  return CODE_VMEM_OK;
}

int
code_vmem_set_pinned (code_vmem_t* vm, uint16_t owner, uint32_t span_page,
                      int pinned)
{
  if (!vm_ok (vm) || owner == 0u)
    return CODE_VMEM_E_INVAL;
  uint32_t first = 0u;
  uint32_t count = 0u;
  const int rc   = span_lookup (vm, owner, &first, &count);
  if (rc != CODE_VMEM_OK)
    return rc;
  if (span_page >= count)
    return CODE_VMEM_E_INVAL;
  if (pinned)
    vm->pages[first + span_page].flags |= CODE_PAGE_FLAG_PINNED;
  else
    vm->pages[first + span_page].flags &= (uint8_t) ~CODE_PAGE_FLAG_PINNED;
  return CODE_VMEM_OK;
}

int
code_vmem_set_evict_limit (code_vmem_t* vm, uint32_t max_resident)
{
  if (!vm_ok (vm))
    return CODE_VMEM_E_INVAL;
  vm->evict_limit = max_resident;
  return CODE_VMEM_OK;
}

static int
evict_page_locked (code_vmem_t* vm, uint32_t idx, uint16_t owner,
                   uint32_t span_page)
{
  code_page_t* p = &vm->pages[idx];
  if (p->state != CODE_PAGE_RESIDENT)
    return CODE_VMEM_E_NOTFOUND;
  if ((p->flags & CODE_PAGE_FLAG_PINNED) != 0u)
    return CODE_VMEM_E_NOTFOUND;
  if (vm->ops.can_evict != NULL
      && vm->ops.can_evict (vm->ctx, owner, span_page) == 0)
    return CODE_VMEM_E_NOTFOUND;
  const int rc = write_stub_page (vm, idx, p->isa);
  if (rc != CODE_VMEM_OK)
    return rc;
  set_state (vm, p, CODE_PAGE_STUBBED);
  p->last_used = 0u;
  vm->evictions++;
  return CODE_VMEM_OK;
}

int
code_vmem_evict_page (code_vmem_t* vm, uint16_t owner, uint32_t span_page)
{
  if (!vm_ok (vm) || owner == 0u)
    return CODE_VMEM_E_INVAL;
  uint32_t first = 0u;
  uint32_t count = 0u;
  const int rc   = span_lookup (vm, owner, &first, &count);
  if (rc != CODE_VMEM_OK)
    return rc;
  if (span_page >= count)
    return CODE_VMEM_E_INVAL;
  return evict_page_locked (vm, first + span_page, owner, span_page);
}

/* Wrap-aware comparison of 16-bit LRU generations (serial number arithmetic). */
static int
lru_before (uint16_t a, uint16_t b)
{
  return (int) (int16_t) (a - b) < 0;
}

int
code_vmem_evict_lru (code_vmem_t* vm, uint16_t owner,
                     uint32_t protect_span_page)
{
  if (!vm_ok (vm) || owner == 0u)
    return CODE_VMEM_E_INVAL;
  uint32_t first = 0u;
  uint32_t count = 0u;
  int rc = span_lookup (vm, owner, &first, &count);
  if (rc != CODE_VMEM_OK)
    return rc;
  int      victim = -1;
  uint16_t oldest = 0u;
  for (uint32_t j = 0u; j < count; ++j)
    {
      if (j == protect_span_page)
        continue;
      const code_page_t* p = &vm->pages[first + j];
      if (p->state != CODE_PAGE_RESIDENT
          || (p->flags & CODE_PAGE_FLAG_PINNED) != 0u)
        continue;
      if (vm->ops.can_evict != NULL
          && vm->ops.can_evict (vm->ctx, owner, j) == 0)
        continue;
      if (victim < 0 || lru_before (p->last_used, oldest))
        {
          oldest = p->last_used;
          victim = (int) j;
        }
    }
  if (victim < 0)
    return CODE_VMEM_E_NOTFOUND;
  rc = evict_page_locked (vm, first + (uint32_t) victim, owner,
                          (uint32_t) victim);
  return rc == CODE_VMEM_E_NOTFOUND ? CODE_VMEM_E_NOTFOUND : rc;
}

int
code_vmem_free_span (code_vmem_t* vm, uint16_t owner)
{
  if (!vm_ok (vm) || owner == 0u)
    return CODE_VMEM_E_INVAL;
  uint32_t first = 0u;
  uint32_t count = 0u;
  int      rc    = span_lookup (vm, owner, &first, &count);
  if (rc != CODE_VMEM_OK)
    return rc;
  for (uint32_t j = 0u; j < count; ++j)
    if (vm->pages[first + j].state == CODE_PAGE_LOADING)
      return CODE_VMEM_E_BUSY;

  /* Make sure stale code bytes cannot be executed after the owner is gone. */
  for (uint32_t j = 0u; j < count; ++j)
    {
      const uint8_t pisa = vm->pages[first + j].isa;
      const int src = write_stub_page (vm, first + j,
                                       (pisa == CODE_VMEM_ISA_ARM
                                        || pisa == CODE_VMEM_ISA_RISCV)
                                           ? pisa
                                           : vm->isa);
      if (rc == CODE_VMEM_OK && src != CODE_VMEM_OK)
        rc = src;
    }

  for (uint32_t j = 0u; j < count; ++j)
    {
      code_page_t* p = &vm->pages[first + j];
      set_state (vm, p, CODE_PAGE_FREE);
      memset (p, 0, sizeof *p);
      p->state = CODE_PAGE_FREE;
    }
  vm->free_spans++;
  return rc;
}

int
code_vmem_span_info (const code_vmem_t* vm, uint16_t owner, uintptr_t* out_base,
                     uint32_t* out_pages)
{
  if (!vm_ok (vm) || owner == 0u || out_base == NULL || out_pages == NULL)
    return CODE_VMEM_E_INVAL;
  uint32_t first = 0u;
  uint32_t count = 0u;
  const int rc   = span_lookup (vm, owner, &first, &count);
  if (rc != CODE_VMEM_OK)
    return rc;
  *out_base  = vm->base
               + (uintptr_t)first * (uintptr_t) CODE_VMEM_PAGE_SIZE;
  *out_pages = count;
  return CODE_VMEM_OK;
}

int
code_vmem_page_state (const code_vmem_t* vm, uintptr_t pc)
{
  if (!vm_ok (vm) || pc < vm->base)
    return -1;
  const uintptr_t off = pc - vm->base;
  if (off / CODE_VMEM_PAGE_SIZE >= vm->page_count)
    return -1;
  return (int)vm->pages[off / CODE_VMEM_PAGE_SIZE].state;
}

code_fault_result_t
code_vmem_fault (code_vmem_t* vm, uintptr_t pc)
{
  if (!vm_ok (vm) || pc < vm->base)
    return CODE_FAULT_NOT_ARENA;
  const uintptr_t off = pc - vm->base;
  if (off / CODE_VMEM_PAGE_SIZE >= vm->page_count)
    return CODE_FAULT_NOT_ARENA;
  const uint32_t idx  = (uint32_t) (off / CODE_VMEM_PAGE_SIZE);
  code_page_t*   page = &vm->pages[idx];

  switch ((code_page_state_t)page->state)
    {
    case CODE_PAGE_RESIDENT:
      page->last_used = (uint16_t) ++vm->clock;
      return CODE_FAULT_REAL;
    case CODE_PAGE_FAULTED:
      return CODE_FAULT_FAULTED;
    case CODE_PAGE_LOADING:
      vm->busy++;
      return CODE_FAULT_BUSY;
    case CODE_PAGE_FREE:
      return CODE_FAULT_NOT_OWNED;
    case CODE_PAGE_STUBBED:
      break;
    default:
      return CODE_FAULT_INVAL;
    }

  vm->faults++;
  set_state (vm, page, CODE_PAGE_LOADING);
  const uintptr_t addr = vm->base
                         + (uintptr_t)idx * (uintptr_t) CODE_VMEM_PAGE_SIZE;

  if (vm->ops.read_page (vm->ctx, page->backing_ref, vm->staging) != 0)
    goto failed;
  if (vm->ops.install_page (vm->ctx, addr, vm->staging, CODE_VMEM_PAGE_SIZE)
      != 0)
    goto failed;
  if (vm->ops.verify_page != NULL
      && vm->ops.verify_page (vm->ctx, addr, vm->staging, CODE_VMEM_PAGE_SIZE)
             != 0)
    goto failed;

  set_state (vm, page, CODE_PAGE_RESIDENT);
  page->last_used = (uint16_t) ++vm->clock;
  vm->loads++;
  /* Optional per-owner resident window: evict oldest evictable pages back
   * to trap stubs, never the page just loaded and never PINNED/fixed ones. */
  if (vm->evict_limit != 0u)
    {
      for (;;)
        {
          uint32_t resident = 0u;
          uint32_t first    = 0u;
          uint32_t count    = 0u;
          if (span_lookup (vm, page->owner, &first, &count) != CODE_VMEM_OK)
            break;
          for (uint32_t j = 0u; j < count; ++j)
            if (vm->pages[first + j].state == CODE_PAGE_RESIDENT)
              resident++;
          if (resident <= vm->evict_limit)
            break;
          const int er = code_vmem_evict_lru (vm, page->owner, idx - first);
          if (er != CODE_VMEM_OK)
            break;
        }
    }
  return CODE_FAULT_LOADED;

failed:
  vm->load_failures++;
  set_state (vm, page, CODE_PAGE_FAULTED);
  return CODE_FAULT_FAULTED;
}

void
code_vmem_stats_get (const code_vmem_t* vm, code_vmem_stats_t* out)
{
  if (out == NULL)
    return;
  memset (out, 0, sizeof *out);
  if (!vm_ok (vm))
    return;
  out->total_pages   = vm->page_count;
  out->free_pages    = vm->free_pages;
  out->stubbed_pages = vm->stubbed_pages;
  out->loading_pages = vm->loading_pages;
  out->resident_pages = vm->resident_pages;
  out->faulted_pages = vm->faulted_pages;
  out->alloc_spans   = vm->alloc_spans;
  out->free_spans    = vm->free_spans;
  out->faults        = vm->faults;
  out->loads         = vm->loads;
  out->load_failures = vm->load_failures;
  out->evictions     = vm->evictions;
  out->busy          = vm->busy;
}

uint32_t
code_vmem_crc32 (const void* data, uint32_t len)
{
  static const uint32_t nibble[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
    0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
    0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
  };
  const uint8_t* p = (const uint8_t*) data;
  uint32_t       c = 0xFFFFFFFFu;
  for (uint32_t i = 0u; i < len; ++i)
    {
      c ^= p[i];
      c = (c >> 4) ^ nibble[c & 0x0Fu];
      c = (c >> 4) ^ nibble[c & 0x0Fu];
    }
  return ~c;
}
