/*
 * tlb_shm.c - POSIX-style Named Shared Memory (IPC) in the top 1 MB Global
 *             Virtual Window of libtlb_smmu.a (default 0x6FF00000 - 0x6FFFFFFF).
 *
 * Every segment is mapped into G.global (ASID = 0) with a trailing 4 KB guard
 * page, so:
 *   - All spawned processes & threads (Core 0 and Core 1, any private ASID)
 *     automatically resolve the same VA to the exact same physical frames.
 *   - ARMv8-M LDREX/STREX/LDAEX/STLEX atomics inside SHM are 100% coherent
 *     across BOTH cores (emulated under SIO spinlock 31!).
 *   - Demand-zero allocation: untouched pages consume 0 B SRAM; 1 MB fits in
 *     a single 2 KB L2 page table in PSRAM (0 B SRAM L2 overhead).
 *   - Unlinking a segment unmaps all pages, frees all SRAM frames + microSD
 *     swap slots, and shoots down ASID-0 TLB entries on both cores.
 */

#include "tlb_internal.h"

#include <string.h>

#define G tlb_g

typedef struct shm_slot
{
  char     name[TLB_SHM_NAME_MAX];
  uint32_t va;
  uint32_t size; /* page-aligned usable bytes (followed by 4 KB guard) */
  uint32_t ref_count;
  uint8_t  in_use;
} shm_slot_t;

static shm_slot_t s_shm[TLB_MAX_SHM];

static inline uint32_t
page_align_up (uint32_t n)
{
  return (n + TLB_PAGE_MASK) & ~TLB_PAGE_MASK;
}

static inline uint32_t
shm_region_base_l (void)
{
  if (G.cfg.window_size >= TLB_SHM_REGION_SIZE)
    return G.cfg.window_base + G.cfg.window_size - TLB_SHM_REGION_SIZE;
  return G.cfg.window_base;
}

static inline uint32_t
shm_region_size_l (void)
{
  return (G.cfg.window_size >= TLB_SHM_REGION_SIZE) ? TLB_SHM_REGION_SIZE
                                                    : G.cfg.window_size;
}

static bool
valid_shm_name (const char* name)
{
  if (!name || name[0] == '\0')
    return false;
  size_t len = 0u;
  while (name[len] != '\0')
    {
      if (++len >= TLB_SHM_NAME_MAX)
        return false;
    }
  return true;
}

static shm_slot_t*
find_shm_l (const char* name)
{
  for (unsigned i = 0u; i < TLB_MAX_SHM; ++i)
    if (s_shm[i].in_use && strcmp (s_shm[i].name, name) == 0)
      return &s_shm[i];
  return NULL;
}

/* First-fit allocator inside [shm_base, shm_base + shm_size) reserving
 * `size + 4 KB` (trailing guard page after every named segment). */
static uint32_t
alloc_shm_va_l (uint32_t size)
{
  uint32_t base  = shm_region_base_l ();
  uint32_t limit = base + shm_region_size_l ();
  uint32_t need  = size + TLB_PAGE_SIZE; /* include 4 KB guard page */
  uint32_t cand  = base;

  while (cand + need >= cand && cand + need <= limit)
    {
      uint32_t next_jump = 0u;
      for (unsigned i = 0u; i < TLB_MAX_SHM; ++i)
        {
          if (!s_shm[i].in_use)
            continue;
          uint32_t s_lo = s_shm[i].va;
          uint32_t s_hi = s_shm[i].va + s_shm[i].size + TLB_PAGE_SIZE;
          if (cand < s_hi && s_lo < cand + need)
            {
              if (s_hi > next_jump)
                next_jump = s_hi;
            }
        }
      if (next_jump == 0u)
        return cand;
      cand = next_jump;
    }
  return 0u;
}

void
tlb_shm_reset_l (void)
{
  memset (s_shm, 0, sizeof (s_shm));
}

void*
tlb_shm_open (const char* name, size_t bytes, uint32_t flags)
{
  if (!G.ready || !valid_shm_name (name))
    return NULL;

  uint32_t s = tlb_port_lock ();

  shm_slot_t* seg = find_shm_l (name);
  if (seg != NULL)
    {
      if ((flags & TLB_SHM_CREAT) && (flags & TLB_SHM_EXCL))
        {
          tlb_port_unlock (s);
          return NULL;
        }
      if (bytes > 0u && page_align_up ((uint32_t)bytes) > seg->size)
        {
          tlb_port_unlock (s);
          return NULL;
        }
      if (flags & TLB_SHM_TRUNC)
        (void)tlb_discard_range_l (&G.global, seg->va, seg->size);
      seg->ref_count++;
      uint32_t va = seg->va;
      tlb_port_unlock (s);
      return (void*)(uintptr_t)va;
    }

  /* Segment does not exist yet: require TLB_SHM_CREAT and non-zero size. */
  if (!(flags & TLB_SHM_CREAT) || bytes == 0u)
    {
      tlb_port_unlock (s);
      return NULL;
    }

  uint32_t need = page_align_up ((uint32_t)bytes);
  if (need == 0u || need + TLB_PAGE_SIZE > shm_region_size_l ())
    {
      tlb_port_unlock (s);
      return NULL;
    }

  shm_slot_t* free_slot = NULL;
  for (unsigned i = 0u; i < TLB_MAX_SHM; ++i)
    if (!s_shm[i].in_use)
      {
        free_slot = &s_shm[i];
        break;
      }
  if (!free_slot)
    {
      tlb_port_unlock (s);
      return NULL;
    }

  uint32_t va = alloc_shm_va_l (need);
  if (va == 0u)
    {
      tlb_port_unlock (s);
      return NULL;
    }

  /* Register lazy demand-zero global VMA (ASID = 0 -> shared by all apps!). */
  int rc = tlb_vma_add_l (&G.global, va, va + need, TLB_PROT_RW, TLB_SRC_ANON,
                          true, NULL, NULL, 0u);
  if (rc != TLB_OK)
    {
      tlb_port_unlock (s);
      return NULL;
    }

  memset (free_slot, 0, sizeof (*free_slot));
  size_t nlen = strlen (name);
  memcpy (free_slot->name, name, nlen + 1u);
  free_slot->va        = va;
  free_slot->size      = need;
  free_slot->ref_count = 1u;
  free_slot->in_use    = 1u;

  tlb_port_unlock (s);
  return (void*)(uintptr_t)va;
}

int
tlb_shm_close (const char* name)
{
  if (!G.ready || !valid_shm_name (name))
    return TLB_E_INVAL;
  uint32_t    s   = tlb_port_lock ();
  shm_slot_t* seg = find_shm_l (name);
  if (!seg)
    {
      tlb_port_unlock (s);
      return TLB_E_INVAL;
    }
  if (seg->ref_count > 0u)
    seg->ref_count--;
  tlb_port_unlock (s);
  return TLB_OK;
}

int
tlb_shm_unlink (const char* name)
{
  if (!G.ready || !valid_shm_name (name))
    return TLB_E_INVAL;
  uint32_t    s   = tlb_port_lock ();
  shm_slot_t* seg = find_shm_l (name);
  if (!seg)
    {
      tlb_port_unlock (s);
      return TLB_E_INVAL;
    }
  uint32_t va   = seg->va;
  uint32_t size = seg->size;
  (void)tlb_unmap_range_l (&G.global, va, size);
  tlb_vma_remove_l (&G.global, va, va + size);
  memset (seg, 0, sizeof (*seg));
  tlb_port_unlock (s);
  return TLB_OK;
}

int
tlb_shm_stat (const char* name, tlb_shm_info_t* out)
{
  if (!G.ready || !valid_shm_name (name) || !out)
    return TLB_E_INVAL;
  uint32_t    s   = tlb_port_lock ();
  shm_slot_t* seg = find_shm_l (name);
  if (!seg)
    {
      tlb_port_unlock (s);
      return TLB_E_INVAL;
    }
  memcpy (out->name, seg->name, TLB_SHM_NAME_MAX);
  out->va        = seg->va;
  out->size      = seg->size;
  out->ref_count = seg->ref_count;
  tlb_port_unlock (s);
  return TLB_OK;
}

unsigned
tlb_shm_list (tlb_shm_info_t* out, unsigned max_out)
{
  if (!G.ready)
    return 0u;
  uint32_t s = tlb_port_lock ();
  unsigned n = 0u;
  for (unsigned i = 0u; i < TLB_MAX_SHM; ++i)
    {
      if (!s_shm[i].in_use)
        continue;
      if (out && n < max_out)
        {
          memcpy (out[n].name, s_shm[i].name, TLB_SHM_NAME_MAX);
          out[n].va        = s_shm[i].va;
          out[n].size      = s_shm[i].size;
          out[n].ref_count = s_shm[i].ref_count;
        }
      n++;
    }
  tlb_port_unlock (s);
  return n;
}

void
tlb_shm_region_info (uint32_t* out_base, uint32_t* out_size,
                     uint32_t* out_used_bytes)
{
  uint32_t s = tlb_port_lock ();
  if (out_base)
    *out_base = shm_region_base_l ();
  if (out_size)
    *out_size = shm_region_size_l ();
  if (out_used_bytes)
    {
      uint32_t used = 0u;
      for (unsigned i = 0u; i < TLB_MAX_SHM; ++i)
        if (s_shm[i].in_use)
          used += s_shm[i].size;
      *out_used_bytes = used;
    }
  tlb_port_unlock (s);
}
