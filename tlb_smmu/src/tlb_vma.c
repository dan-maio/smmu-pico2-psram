/*
 * tlb_vma.c - VMA virtual range allocator and Linux/POSIX API
 *             (tlb_mmap, tlb_munmap, tlb_mprotect, tlb_msync,
 *              tlb_madvise, tlb_vmalloc, tlb_vfree).
 */

#include "tlb_internal.h"

#include <string.h>

#define G tlb_g

static inline uint32_t
page_align_up (uint32_t n)
{
  return (n + TLB_PAGE_MASK) & ~TLB_PAGE_MASK;
}

static inline uint32_t
page_align_down (uint32_t n)
{
  return n & ~TLB_PAGE_MASK;
}

tlb_vma_t*
tlb_vma_find_l (tlb_space_t* sp, uint32_t va)
{
  if (!sp)
    return NULL;
  for (uint32_t i = 0u; i < sp->vma_hw; ++i)
    {
      tlb_vma_t* v = &sp->vmas[i];
      if (v->in_use && va >= v->start && va < v->end)
        return v;
    }
  return NULL;
}

static bool
vma_overlaps_l (const tlb_space_t* sp, uint32_t start, uint32_t end)
{
  for (uint32_t i = 0u; i < sp->vma_hw; ++i)
    {
      const tlb_vma_t* v = &sp->vmas[i];
      if (v->in_use && start < v->end && v->start < end)
        return true;
    }
  return false;
}

int
tlb_vma_add_l (tlb_space_t* sp, uint32_t start, uint32_t end, uint8_t prot,
               uint8_t src_kind, bool shared, const void* direct,
               const tlb_backend_t* backend, uint32_t be_off)
{
  /* Its VMA table: from the PSRAM table pool at its first VMA. */
  if (!sp->vmas)
    {
      sp->vmas   = (tlb_vma_t*)tlb_table_alloc_l ();
      sp->vma_hw = 0u;
      if (!sp->vmas)
        return TLB_E_NOMEM;
    }
  /* Replace exact-matching slot or claim first free slot (past the last
   * one in use, if none below it is free). */
  tlb_vma_t* free_slot = NULL;
  for (uint32_t i = 0u; i < sp->vma_hw; ++i)
    {
      tlb_vma_t* v = &sp->vmas[i];
      if (!v->in_use && !free_slot)
        free_slot = v;
      else if (v->in_use && v->start == start && v->end == end)
        {
          free_slot = v;
          break;
        }
    }
  if (!free_slot)
    {
      if (sp->vma_hw >= TLB_MAX_VMAS)
        return TLB_E_NOMEM;
      free_slot = &sp->vmas[sp->vma_hw];
    }
  if ((uint32_t)(free_slot - sp->vmas) >= sp->vma_hw)
    sp->vma_hw = (uint8_t)(free_slot - sp->vmas + 1);

  free_slot->start    = start;
  free_slot->end      = end;
  free_slot->prot     = prot;
  free_slot->src_kind = src_kind;
  free_slot->shared   = shared ? 1u : 0u;
  free_slot->in_use   = 1u;
  free_slot->direct   = direct;
  free_slot->backend  = backend;
  free_slot->be_off   = be_off;
  return TLB_OK;
}

void
tlb_vma_remove_l (tlb_space_t* sp, uint32_t start, uint32_t end)
{
  for (uint32_t i = 0u; i < sp->vma_hw; ++i)
    {
      tlb_vma_t* v = &sp->vmas[i];
      if (!v->in_use)
        continue;
      if (start <= v->start && end >= v->end)
        v->in_use = 0u;
      else if (start <= v->start && end > v->start && end < v->end)
        {
          uint32_t delta = end - v->start;
          v->start       = end;
          if (v->direct)
            v->direct = (const uint8_t*)v->direct + delta;
          v->be_off += delta;
        }
      else if (start > v->start && start < v->end && end >= v->end)
        v->end = start;
    }
  /* The table stays (freed with the space); scans stop sooner. */
  while (sp->vma_hw > 0u && !sp->vmas[sp->vma_hw - 1u].in_use)
    sp->vma_hw--;
}

/* First-fit virtual hole search in [window_base, window_base + window_size).
 * Reserves `need_len` bytes (which includes a trailing guard page if asked). */
static uint32_t
find_free_va_l (tlb_space_t* sp, uint32_t need_len)
{
  uint32_t win_lo = G.cfg.window_base;
  uint32_t win_hi = win_lo + G.cfg.window_size;
  /* Reserve the top TLB_SHM_REGION_SIZE (1 MB) for POSIX named SHM IPC! */
  if (G.cfg.window_size >= 2u * TLB_SHM_REGION_SIZE)
    win_hi -= TLB_SHM_REGION_SIZE;

  /* Try starting from sp->next_mmap_va, then wrap once to win_lo. */
  for (int pass = 0; pass < 2; ++pass)
    {
      uint32_t cand = (pass == 0 && sp->next_mmap_va >= win_lo
                       && sp->next_mmap_va < win_hi)
                          ? sp->next_mmap_va
                          : win_lo;
      uint32_t limit = (pass == 0) ? win_hi : sp->next_mmap_va;
      if (limit > win_hi)
        limit = win_hi;

      while (cand + need_len >= cand && cand + need_len <= limit)
        {
          /* Never auto-place in the fixed shared-library data window. */
          if (cand < TLB_LIB_FIXED_END && cand + need_len > TLB_LIB_FIXED_BASE)
            {
              cand = TLB_LIB_FIXED_END;
              continue;
            }
          /* Find highest overlapping VMA end to skip past it in O(VMAS). */
          uint32_t next_jump = 0u;
          for (uint32_t i = 0u; i < sp->vma_hw; ++i)
            {
              const tlb_vma_t* v = &sp->vmas[i];
              /* Keep at least 1 guard page after every VMA when auto-placing. */
              uint32_t vend = v->end + TLB_PAGE_SIZE;
              if (v->in_use && cand < vend && v->start < cand + need_len)
                {
                  if (vend > next_jump)
                    next_jump = vend;
                }
            }
          if (next_jump == 0u)
            {
              sp->next_mmap_va = cand + need_len;
              return cand;
            }
          cand = next_jump;
        }
    }
  return 0u;
}

static tlb_space_t*
resolve_target_space_l (tlb_space_t* sp_explicit, uint32_t flags)
{
  if (sp_explicit)
    return sp_explicit;
  if (flags & TLB_MAP_GLOBAL)
    return &G.global;
  tlb_space_t* cur = tlb_port_current_space ();
  return cur ? cur : &G.global;
}

void*
tlb_mmap_in (tlb_space_t* sp_explicit, void* addr, size_t len, uint32_t prot,
             uint32_t flags, const void* be_or_ptr, uint32_t offset)
{
  if (!G.ready || len == 0u)
    return TLB_MAP_FAILED;

  uint32_t alen = page_align_up ((uint32_t)len);
  if (alen == 0u || alen > G.cfg.window_size)
    return TLB_MAP_FAILED;

  tlb_src_t            src    = TLB_SRC_ANON;
  const void*          direct = NULL;
  const tlb_backend_t* be     = NULL;
  bool                 shared = (flags & TLB_MAP_SHARED) != 0u;

  if (flags & TLB_MAP_DIRECT)
    {
      src    = TLB_SRC_DIRECT;
      direct = be_or_ptr;
    }
  else if (be_or_ptr && !(flags & TLB_MAP_ANON))
    {
      src = TLB_SRC_BACKEND;
      be  = (const tlb_backend_t*)be_or_ptr;
    }
  else
    {
      src = TLB_SRC_ANON;
    }

  uint32_t     s  = tlb_port_lock ();
  tlb_space_t* sp = resolve_target_space_l (sp_explicit, flags);

  /* More anonymous memory than there could ever be room for (swap still free,
   * and the frames): refused now, not by a fault later. */
  if (src == TLB_SRC_ANON
      && (alen >> TLB_PAGE_SHIFT) > G.nslots - G.used_swap_slots + G.cfg.nframes)
    {
      tlb_port_unlock (s);
      return TLB_MAP_FAILED;
    }

  uint32_t va = (uint32_t)(uintptr_t)addr;
  uint32_t guard_extra = (flags & TLB_MAP_GUARD) ? TLB_PAGE_SIZE : 0u;

  if (va != 0u)
    {
      va = page_align_down (va);
      if (!tlb_in_window (va)
          || (va - G.cfg.window_base) + alen > G.cfg.window_size)
        {
          tlb_port_unlock (s);
          return TLB_MAP_FAILED;
        }
      if (!(flags & TLB_MAP_FIXED) && vma_overlaps_l (sp, va, va + alen))
        va = find_free_va_l (sp, alen + guard_extra);
    }
  else
    {
      va = find_free_va_l (sp, alen + guard_extra);
    }

  if (va == 0u)
    {
      tlb_port_unlock (s);
      return TLB_MAP_FAILED;
    }

  /* The fixed shared-library data window is reserved for TLB_MAP_LIB
   * mappings only (TLB_MAP_FIXED by an app cannot alias it). */
  const bool in_lib_win = va < TLB_LIB_FIXED_END && va + alen > TLB_LIB_FIXED_BASE;
  if ((flags & TLB_MAP_LIB) != 0u)
    {
      if (va < TLB_LIB_FIXED_BASE || va + alen > TLB_LIB_FIXED_END
          || va + alen < va)
        {
          tlb_port_unlock (s);
          return TLB_MAP_FAILED;
        }
    }
  else if (in_lib_win)
    {
      tlb_port_unlock (s);
      return TLB_MAP_FAILED;
    }

  int rc = tlb_map_range_l (sp, va, alen, prot, src, direct, be, offset,
                            shared);
  tlb_port_unlock (s);
  return (rc == TLB_OK) ? (void*)(uintptr_t)va : TLB_MAP_FAILED;
}

void*
tlb_mmap (void* addr, size_t len, uint32_t prot, uint32_t flags,
          const void* be_or_ptr, uint32_t offset)
{
  return tlb_mmap_in (NULL, addr, len, prot, flags, be_or_ptr, offset);
}

int
tlb_munmap_in (tlb_space_t* sp_explicit, void* addr, size_t len)
{
  if (!G.ready || !addr || len == 0u)
    return TLB_E_INVAL;
  uint32_t va   = page_align_down ((uint32_t)(uintptr_t)addr);
  uint32_t alen = page_align_up ((uint32_t)len);

  uint32_t     s  = tlb_port_lock ();
  tlb_space_t* sp = sp_explicit;
  if (!sp)
    {
      tlb_space_t* cur = tlb_port_current_space ();
      sp = (cur && tlb_vma_find_l (cur, va)) ? cur : &G.global;
    }
  int rc = tlb_unmap_range_l (sp, va, alen);
  tlb_port_unlock (s);
  return rc;
}

int
tlb_munmap (void* addr, size_t len)
{
  return tlb_munmap_in (NULL, addr, len);
}

int
tlb_mprotect (void* addr, size_t len, uint32_t prot)
{
  if (!G.ready || !addr || len == 0u)
    return TLB_E_INVAL;
  uint32_t va   = page_align_down ((uint32_t)(uintptr_t)addr);
  uint32_t alen = page_align_up ((uint32_t)len);

  uint32_t     s   = tlb_port_lock ();
  tlb_space_t* cur = tlb_port_current_space ();
  tlb_space_t* sp  = (cur && tlb_vma_find_l (cur, va)) ? cur : &G.global;
  int          rc  = tlb_protect_range_l (sp, va, alen, prot);
  tlb_port_unlock (s);
  return rc;
}

int
tlb_msync (void* addr, size_t len)
{
  if (!G.ready || !addr || len == 0u)
    return TLB_E_INVAL;
  uint32_t va   = page_align_down ((uint32_t)(uintptr_t)addr);
  uint32_t alen = page_align_up ((uint32_t)len);

  uint32_t     s   = tlb_port_lock ();
  tlb_space_t* cur = tlb_port_current_space ();
  tlb_space_t* sp  = (cur && tlb_vma_find_l (cur, va)) ? cur : &G.global;
  int          rc  = tlb_sync_range_l (sp, va, alen);
  tlb_port_unlock (s);
  return rc;
}

int
tlb_madvise_in (tlb_space_t* sp, void* addr, size_t len, int advice)
{
  const uint32_t a = (uint32_t)(uintptr_t)addr;
  if (!G.ready || !sp || !addr || len == 0u || !tlb_in_window (a)
      || len > G.cfg.window_size - (a - G.cfg.window_base))
    return TLB_E_INVAL;
  /* DONTNEED: only the pages the range covers entirely. */
  uint32_t va  = advice == TLB_MADV_DONTNEED ? page_align_up (a) : page_align_down (a);
  uint32_t end = advice == TLB_MADV_DONTNEED ? page_align_down (a + (uint32_t)len)
                                             : page_align_up (a + (uint32_t)len);
  if (advice != TLB_MADV_DONTNEED && advice != TLB_MADV_WILLNEED)
    return advice == TLB_MADV_NORMAL ? TLB_OK : TLB_E_INVAL;
  if (advice == TLB_MADV_WILLNEED && end - va > TLB_WILLNEED_MAX * TLB_PAGE_SIZE)
    end = va + TLB_WILLNEED_MAX * TLB_PAGE_SIZE;

  int rc = TLB_OK;
  while (va < end && rc == TLB_OK)
    {
      uint32_t   s = tlb_port_lock ();
      tlb_vma_t* v = tlb_vma_find_l (sp, va);
      if (!v)
        rc = TLB_E_INVAL;
      else if (advice == TLB_MADV_WILLNEED)
        {
          tlb_prepare_l (sp, va);
          rc = tlb_touch_l (sp, va, false, NULL, NULL, NULL);
          va += TLB_PAGE_SIZE;
        }
      else
        {
          const uint32_t e = v->end < end ? v->end : end;
          rc               = tlb_discard_range_l (sp, va, e - va);
          va               = e;
        }
      tlb_port_unlock (s);
    }
  return rc;
}

int
tlb_madvise (void* addr, size_t len, int advice)
{
  if (!G.ready || !addr)
    return TLB_E_INVAL;
  uint32_t     s   = tlb_port_lock ();
  tlb_space_t* cur = tlb_port_current_space ();
  tlb_space_t* sp  = (cur && tlb_vma_find_l (cur, (uint32_t)(uintptr_t)addr)) ? cur : &G.global;
  tlb_port_unlock (s);
  return tlb_madvise_in (sp, addr, len, advice);
}

void*
tlb_vmalloc (size_t bytes)
{
  void* p = tlb_mmap (NULL, bytes, TLB_PROT_RW,
                      TLB_MAP_ANON | TLB_MAP_GUARD, NULL, 0u);
  return (p == TLB_MAP_FAILED) ? NULL : p;
}

void*
tlb_vmalloc_global (size_t bytes)
{
  void* p = tlb_mmap (NULL, bytes, TLB_PROT_RW,
                      TLB_MAP_ANON | TLB_MAP_GLOBAL | TLB_MAP_GUARD, NULL, 0u);
  return (p == TLB_MAP_FAILED) ? NULL : p;
}

void
tlb_vfree (void* ptr)
{
  if (!ptr || !G.ready)
    return;
  uint32_t     va  = (uint32_t)(uintptr_t)ptr;
  uint32_t     s   = tlb_port_lock ();
  tlb_space_t* cur = tlb_port_current_space ();
  tlb_space_t* sp  = cur;
  tlb_vma_t*   vma = cur ? tlb_vma_find_l (cur, va) : NULL;
  if (!vma)
    {
      sp  = &G.global;
      vma = tlb_vma_find_l (sp, va);
    }
  if (vma && vma->start == va)
    tlb_unmap_range_l (sp, vma->start, vma->end - vma->start);
  tlb_port_unlock (s);
}
