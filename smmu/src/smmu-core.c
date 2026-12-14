/*
 * smmu-core.c - address spaces, mappings, frames, replacement and swap.
 */

#include "smmu-internal.h"

#include <string.h>

smmu_state_t smmu_g;
smmu_fault_info_t smmu_last_fault;

#define G smmu_g

/* ------------------------------------------------------------------------- */
/* Small helpers. */

static inline uint8_t*
frame_addr (uint32_t f)
{
  return (uint8_t*)G.cfg.frame_memory + (f << G.cfg.page_shift);
}

static inline uint32_t
vpn_of (uint32_t va)
{
  return (va - G.cfg.window_base) >> G.cfg.page_shift;
}

static inline uint32_t
va_of (uint32_t vpn)
{
  return G.cfg.window_base + (vpn << G.cfg.page_shift);
}

static void
copy_words (void* dst, const void* src, uint32_t len)
{
  /* Page copies: both sides are word aligned and len is a multiple of 16. */
  uint32_t* d = (uint32_t*)dst;
  const uint32_t* s = (const uint32_t*)src;
  for (uint32_t n = len / 16u; n; --n)
    {
      uint32_t a = s[0], b = s[1], c = s[2], e = s[3];
      d[0] = a;
      d[1] = b;
      d[2] = c;
      d[3] = e;
      d += 4;
      s += 4;
    }
}

static smmu_map_t*
find_map (smmu_space_t* sp, uint32_t va)
{
  for (unsigned i = 0; i < SMMU_MAX_MAPS; ++i)
    {
      smmu_map_t* m = &sp->map[i];
      if (va >= m->start && va < m->end)
        return m;
    }
  return NULL;
}

static smmu_space_t*
current_space (void)
{
  return smmu_port_current_space ();
}

/* The space and mapping that own va: the hint (or the current space) first,
 * then the global space. */
static smmu_space_t*
resolve (smmu_space_t* hint, uint32_t va, smmu_map_t** out)
{
  smmu_space_t* sp = hint ? hint : current_space ();
  smmu_map_t* m;
  if (sp != NULL && sp != &G.global && (m = find_map (sp, va)) != NULL)
    {
      *out = m;
      return sp;
    }
  if ((m = find_map (&G.global, va)) != NULL)
    {
      *out = m;
      return &G.global;
    }
  return NULL;
}

/* ------------------------------------------------------------------------- */
/* Swap slots. */

static int
slot_alloc_l (void)
{
  uint32_t* bm = G.cfg.swap_bitmap;
  uint32_t nwords = (G.nslots + 31u) / 32u;
  uint32_t start = G.swap_hand;
  if (start >= nwords)
    start = 0;
  for (uint32_t i = 0; i < nwords; ++i)
    {
      uint32_t w = start + i;
      if (w >= nwords)
        w -= nwords;
      if (bm[w] != 0xFFFFFFFFu)
        {
          for (uint32_t b = 0; b < 32u; ++b)
            {
              uint32_t s = w * 32u + b;
              if (s >= G.nslots)
                break;
              if ((bm[w] & (1u << b)) == 0)
                {
                  bm[w] |= 1u << b;
                  G.swap_hand = w;
                  return (int)s;
                }
            }
        }
    }
  return -1;
}

static void
slot_free_l (uint32_t s)
{
  G.cfg.swap_bitmap[s / 32u] &= ~(1u << (s % 32u));
}

/* ------------------------------------------------------------------------- */
/* Backend I/O. */

static int
be_read (const smmu_backend_t* be, uint32_t off, void* dst, uint32_t len)
{
  int r = be->read (be, off, dst, len);
  if (r != SMMU_OK || (be->flags & SMMU_BE_VERIFY) == 0)
    return r;
  /* Read again and compare, word by word, against the backend. */
  for (unsigned tries = 0; tries < 8u; ++tries)
    {
      uint32_t bad = 0;
      uint32_t tmp[4];
      for (uint32_t o = 0; o < len && bad == 0; o += sizeof tmp)
        {
          if (be->read (be, off + o, tmp, sizeof tmp) != SMMU_OK)
            return SMMU_E_IO;
          if (memcmp (tmp, (uint8_t*)dst + o, sizeof tmp) != 0)
            bad = 1;
        }
      if (bad == 0)
        return SMMU_OK;
      G.st.verify_retries++;
      r = be->read (be, off, dst, len);
      if (r != SMMU_OK)
        return r;
    }
  return SMMU_E_IO;
}

/* ------------------------------------------------------------------------- */
/* Eviction and frame allocation. */

/* Write the page out if needed and free its frame. */
static int
evict_l (uint32_t f)
{
  smmu_frame_t* fd = &G.cfg.frame_desc[f];
  smmu_space_t* sp = fd->owner;
  smmu_pte_t* pte = &sp->pte[fd->vpn];
  uint32_t va = va_of (fd->vpn);

  if (pte->flags & SMMU_PTE_DIRTY)
    {
      smmu_map_t* m = find_map (sp, va);
      if (m != NULL && m->kind == SMMU_MAP_BACKEND)
        {
          if (m->backend->write (m->backend, m->offset + (va - m->start),
                                 frame_addr (f), G.psize)
              != SMMU_OK)
            return SMMU_E_IO;
          G.st.backend_outs++;
        }
      else
        {
          if (G.cfg.swap == NULL)
            return SMMU_E_NOMEM;
          if (pte->slot == 0)
            {
              int s = slot_alloc_l ();
              if (s < 0)
                return SMMU_E_NOMEM;
              pte->slot = (uint32_t)(s + 1);
            }
          uint32_t off = (uint32_t)(pte->slot - 1u) << G.cfg.page_shift;
          if (G.cfg.swap->write (G.cfg.swap, off, frame_addr (f), G.psize)
              != SMMU_OK)
            return SMMU_E_IO;
          G.st.swap_outs++;
        }
    }

  pte->flags = 0; /* keeps the slot: a clean copy may stay in swap */
  fd->owner = NULL;
  smmu_tlb_flush_l ();
  G.free_frames++;
  G.st.evictions++;
  return SMMU_OK;
}

/* A free frame, evicting one with the clock algorithm if needed. */
static int
frame_alloc_l (void)
{
  uint32_t n = G.cfg.nframes;
  for (uint32_t step = 0; step < 3u * n; ++step)
    {
      uint32_t f = G.hand;
      G.hand = (G.hand + 1u == n) ? 0 : G.hand + 1u;
      smmu_frame_t* fd = &G.cfg.frame_desc[f];
      if (fd->owner == NULL)
        return (int)f;
      if (fd->pin != 0)
        continue;
      smmu_pte_t* pte = &fd->owner->pte[fd->vpn];
      if (pte->flags & SMMU_PTE_ACCESSED)
        {
          pte->flags &= (uint8_t)~SMMU_PTE_ACCESSED;
          continue;
        }
      if (evict_l (f) == SMMU_OK)
        return (int)f;
    }
  return -1;
}

static int
page_in_l (smmu_space_t* sp, smmu_map_t* m, uint32_t vpn)
{
  smmu_pte_t* pte = &sp->pte[vpn];
  int f = frame_alloc_l ();
  if (f < 0)
    return SMMU_E_NOMEM;
  uint8_t* dst = frame_addr ((uint32_t)f);
  uint32_t va = va_of (vpn);
  uint32_t off = m->offset + (va - m->start);
  int r = SMMU_OK;

  if (pte->slot != 0)
    {
      r = G.cfg.swap->read (G.cfg.swap,
                            (uint32_t)(pte->slot - 1u) << G.cfg.page_shift,
                            dst, G.psize);
      G.st.swap_ins++;
    }
  else if (m->kind == SMMU_MAP_ANON)
    {
      memset (dst, 0, G.psize);
      G.st.zero_fills++;
    }
  else if (m->kind == SMMU_MAP_COPY && m->src != NULL)
    {
      copy_words (dst, (const uint8_t*)m->src + off, G.psize);
      G.st.copy_ins++;
    }
  else
    {
      r = be_read (m->backend, off, dst, G.psize);
      if (m->kind == SMMU_MAP_COPY)
        G.st.copy_ins++;
      else
        G.st.backend_ins++;
    }
  if (r != SMMU_OK)
    return SMMU_E_IO; /* the frame stays free */

  smmu_frame_t* fd = &G.cfg.frame_desc[f];
  fd->owner = sp;
  fd->vpn = vpn;
  fd->pin = 0;
  G.free_frames--;
  pte->frame = (uint16_t)f;
  pte->flags = SMMU_PTE_PRESENT;
  G.st.page_ins++;
  return SMMU_OK;
}

int
smmu_touch_l (smmu_space_t* hint, uint32_t va, bool write, uint8_t** out)
{
  uint32_t vpn = vpn_of (va);
  unsigned need = write ? SMMU_PROT_WRITE : SMMU_PROT_READ;
  uint8_t set = (uint8_t)(SMMU_PTE_ACCESSED | (write ? SMMU_PTE_DIRTY : 0));
  smmu_tlb_t* t = NULL;
  smmu_space_t* cur = NULL;

  if (hint == NULL)
    {
      /* The fault path: try the last translation of this core first. */
      cur = current_space ();
      t = &G.tlb[smmu_port_cpu_id ()];
      if (t->valid && t->vpn == vpn && t->space == cur && (t->prot & need))
        {
          t->pte->flags |= set;
          *out = t->base + (va & G.pmask);
          return SMMU_OK;
        }
    }

  smmu_map_t* m;
  smmu_space_t* sp = resolve (hint ? hint : cur, va, &m);
  if (sp == NULL)
    return SMMU_E_FAULT;
  if ((m->prot & need) == 0)
    return SMMU_E_ACCESS;
  smmu_pte_t* pte = &sp->pte[vpn];
  if ((pte->flags & SMMU_PTE_PRESENT) == 0)
    {
      int r = page_in_l (sp, m, vpn);
      if (r != SMMU_OK)
        return r;
    }
  pte->flags |= set;
  uint8_t* base = frame_addr (pte->frame);
  if (t != NULL)
    {
      t->space = cur;
      t->pte = pte;
      t->base = base;
      t->vpn = vpn;
      t->prot = m->prot;
      t->valid = 1;
    }
  *out = base + (va & G.pmask);
  return SMMU_OK;
}

/* Release the pages of [start, end) in sp. */
static int
release_l (smmu_space_t* sp, uint32_t start, uint32_t end, bool check_only)
{
  if (!check_only)
    smmu_tlb_flush_l ();
  for (uint32_t va = start; va < end; va += G.psize)
    {
      smmu_pte_t* pte = &sp->pte[vpn_of (va)];
      if (check_only)
        {
          if ((pte->flags & SMMU_PTE_PRESENT)
              && G.cfg.frame_desc[pte->frame].pin != 0)
            return SMMU_E_BUSY;
          continue;
        }
      if (pte->flags & SMMU_PTE_PRESENT)
        {
          G.cfg.frame_desc[pte->frame].owner = NULL;
          G.free_frames++;
        }
      if (pte->slot != 0)
        slot_free_l (pte->slot - 1u);
      pte->flags = 0;
      pte->slot = 0;
    }
  return SMMU_OK;
}

/* ------------------------------------------------------------------------- */
/* Exclusive monitor emulation. One reservation per core; any emulated store
 * to the granule, by any core, cancels it. */

void
smmu_excl_set_l (unsigned cpu, uint32_t va)
{
  G.excl[cpu].va = va & ~7u;
  G.excl[cpu].valid = 1;
}

bool
smmu_excl_check_l (unsigned cpu, uint32_t va)
{
  bool ok = G.excl[cpu].valid && G.excl[cpu].va == (va & ~7u);
  G.excl[cpu].valid = 0;
  return ok;
}

void
smmu_excl_clear_l (unsigned cpu)
{
  G.excl[cpu].valid = 0;
}

static inline void
excl_store_l (uint32_t va, unsigned size)
{
  for (unsigned c = 0; c < SMMU_MAX_CPUS; ++c)
    {
      if (G.excl[c].valid && G.excl[c].va <= va + size - 1u
          && va <= G.excl[c].va + 7u)
        G.excl[c].valid = 0;
    }
}

int
smmu_access_l (uint32_t va, unsigned size, bool write, uint32_t* val)
{
  uint8_t* p;
  if (write)
    {
      G.st.writes++;
      excl_store_l (va, size);
    }
  else
    G.st.reads++;

  if ((va & G.pmask) + size <= G.psize)
    {
      int r = smmu_touch_l (NULL, va, write, &p);
      if (r != SMMU_OK)
        return r;
      if (write)
        {
          if (size == 4)
            memcpy (p, val, 4);
          else if (size == 2)
            {
              uint16_t h = (uint16_t)*val;
              memcpy (p, &h, 2);
            }
          else
            *p = (uint8_t)*val;
        }
      else
        {
          if (size == 4)
            memcpy (val, p, 4);
          else if (size == 2)
            {
              uint16_t h;
              memcpy (&h, p, 2);
              *val = h;
            }
          else
            *val = *p;
        }
      return SMMU_OK;
    }

  /* Crosses a page boundary: byte by byte, little-endian. */
  uint32_t v = write ? *val : 0;
  for (unsigned i = 0; i < size; ++i)
    {
      int r = smmu_touch_l (NULL, va + i, write, &p);
      if (r != SMMU_OK)
        return r;
      if (write)
        *p = (uint8_t)(v >> (8u * i));
      else
        v |= (uint32_t)*p << (8u * i);
    }
  if (!write)
    *val = v;
  return SMMU_OK;
}

/* ------------------------------------------------------------------------- */
/* Public API. */

uint32_t
smmu_space_entries (void)
{
  return G.npages;
}

uint32_t
smmu_page_size (void)
{
  return G.psize;
}

smmu_space_t*
smmu_global_space (void)
{
  return &G.global;
}

int
smmu_init (const smmu_config_t* cfg)
{
  if (cfg == NULL || cfg->page_shift < 8u || cfg->page_shift > 16u)
    return SMMU_E_INVAL;
  uint32_t psize = 1u << cfg->page_shift;
  if ((cfg->window_base & (psize - 1u)) || (cfg->window_size & (psize - 1u))
      || cfg->window_size == 0 || cfg->nframes == 0
      || cfg->nframes > 65535u || cfg->frame_memory == NULL
      || ((uintptr_t)cfg->frame_memory & 7u) || cfg->frame_desc == NULL
      || cfg->global_pte == NULL)
    return SMMU_E_INVAL;
  if (cfg->swap != NULL)
    {
      if (cfg->swap->flags
          & (SMMU_BE_WEAR_LIMITED | SMMU_BE_SLOW | SMMU_BE_READONLY))
        return SMMU_E_INVAL; /* flash or slow devices are never swap */
      uint32_t nslots = cfg->swap->size >> cfg->page_shift;
      if (cfg->swap_bitmap == NULL || nslots == 0
          || nslots > SMMU_MAX_SWAP_SLOTS || cfg->swap->size > (1u << 30))
        return SMMU_E_INVAL;
    }

  memset (&G, 0, sizeof G);
  G.cfg = *cfg;
  G.psize = psize;
  G.pmask = psize - 1u;
  G.npages = cfg->window_size >> cfg->page_shift;
  G.nslots = cfg->swap ? cfg->swap->size >> cfg->page_shift : 0;
  G.free_frames = cfg->nframes;
  memset (cfg->frame_desc, 0, cfg->nframes * sizeof (smmu_frame_t));
  if (cfg->swap)
    memset (cfg->swap_bitmap, 0, ((G.nslots + 31u) / 32u) * 4u);
  smmu_space_init (&G.global, cfg->global_pte, "global");
  G.ready = true;
  return SMMU_OK;
}

int
smmu_space_init (smmu_space_t* sp, smmu_pte_t* pte, const char* name)
{
  if (sp == NULL || pte == NULL)
    return SMMU_E_INVAL;
  memset (sp, 0, sizeof *sp);
  memset (pte, 0, G.npages * sizeof (smmu_pte_t));
  sp->pte = pte;
  sp->name = name;
  return SMMU_OK;
}

void
smmu_activate (smmu_space_t* sp)
{
  uint32_t s = smmu_port_lock ();
  G.active[smmu_port_cpu_id ()] = sp;
  smmu_tlb_flush_l ();
  smmu_port_unlock (s);
}

/* Split the mapping that strictly contains addr into two at addr. */
static int
split_l (smmu_space_t* sp, uint32_t addr)
{
  smmu_map_t* m = find_map (sp, addr);
  if (m == NULL || m->start == addr)
    return SMMU_OK;
  for (unsigned i = 0; i < SMMU_MAX_MAPS; ++i)
    {
      smmu_map_t* n = &sp->map[i];
      if (n->start == 0 && n->end == 0)
        {
          *n = *m;
          n->start = addr;
          n->offset = m->offset + (addr - m->start);
          m->end = addr;
          return SMMU_OK;
        }
    }
  return SMMU_E_NOMEM;
}

static bool
range_ok (uint32_t va, uint32_t len)
{
  return len != 0 && ((va | len) & G.pmask) == 0 && smmu_in_window (va)
         && len <= G.cfg.window_size - (va - G.cfg.window_base);
}

int
smmu_map (smmu_space_t* sp, uint32_t va, uint32_t len, unsigned prot,
          smmu_map_kind_t kind, const void* src,
          const smmu_backend_t* backend, uint32_t offset)
{
  if (sp == NULL || !range_ok (va, len) || (offset & G.pmask))
    return SMMU_E_INVAL;
  if (kind == SMMU_MAP_COPY && src == NULL && backend == NULL)
    return SMMU_E_INVAL;
  if (kind == SMMU_MAP_COPY && src != NULL && ((uintptr_t)src & 3u))
    return SMMU_E_INVAL;
  if (kind == SMMU_MAP_BACKEND && backend == NULL)
    return SMMU_E_INVAL;
  if (backend != NULL)
    {
      if (offset > backend->size || len > backend->size - offset)
        return SMMU_E_INVAL;
      if (backend->flags & SMMU_BE_SLOW)
        return SMMU_E_INVAL; /* needs the pager thread */
      if (kind == SMMU_MAP_BACKEND && (prot & SMMU_PROT_WRITE)
          && (backend->flags & (SMMU_BE_READONLY | SMMU_BE_WEAR_LIMITED)))
        return SMMU_E_INVAL; /* write-back to flash is not done here */
    }

  uint32_t s = smmu_port_lock ();
  int r = SMMU_E_NOMEM;
  for (unsigned i = 0; i < SMMU_MAX_MAPS; ++i)
    {
      smmu_map_t* m = &sp->map[i];
      if (m->start < va + len && va < m->end)
        {
          r = SMMU_E_EXIST;
          goto out;
        }
    }
  for (unsigned i = 0; i < SMMU_MAX_MAPS; ++i)
    {
      smmu_map_t* m = &sp->map[i];
      if (m->start == 0 && m->end == 0)
        {
          release_l (sp, va, va + len, false); /* stale slots; flushes */
          m->start = va;
          m->end = va + len;
          m->prot = (uint8_t)prot;
          m->kind = (uint8_t)kind;
          m->src = src;
          m->backend = backend;
          m->offset = offset;
          r = SMMU_OK;
          break;
        }
    }
out:
  smmu_port_unlock (s);
  return r;
}

int
smmu_unmap (smmu_space_t* sp, uint32_t va, uint32_t len)
{
  if (sp == NULL || !range_ok (va, len))
    return SMMU_E_INVAL;
  uint32_t s = smmu_port_lock ();
  int r = release_l (sp, va, va + len, true);
  if (r == SMMU_OK)
    r = split_l (sp, va);
  if (r == SMMU_OK)
    r = split_l (sp, va + len);
  if (r == SMMU_OK)
    {
      for (unsigned i = 0; i < SMMU_MAX_MAPS; ++i)
        {
          smmu_map_t* m = &sp->map[i];
          if (m->end != 0 && m->start >= va && m->end <= va + len)
            {
              /* Dirty pages of a shared backend are written back first. */
              if (m->kind == SMMU_MAP_BACKEND)
                {
                  for (uint32_t a = m->start; a < m->end; a += G.psize)
                    {
                      smmu_pte_t* pte = &sp->pte[vpn_of (a)];
                      if ((pte->flags & SMMU_PTE_PRESENT)
                          && (pte->flags & SMMU_PTE_DIRTY))
                        {
                          m->backend->write (m->backend,
                                             m->offset + (a - m->start),
                                             frame_addr (pte->frame),
                                             G.psize);
                          G.st.backend_outs++;
                        }
                    }
                }
              release_l (sp, m->start, m->end, false);
              memset (m, 0, sizeof *m);
            }
        }
    }
  smmu_port_unlock (s);
  return r;
}

int
smmu_protect (smmu_space_t* sp, uint32_t va, uint32_t len, unsigned prot)
{
  if (sp == NULL || !range_ok (va, len))
    return SMMU_E_INVAL;
  uint32_t s = smmu_port_lock ();
  int r = split_l (sp, va);
  if (r == SMMU_OK)
    r = split_l (sp, va + len);
  if (r == SMMU_OK)
    {
      for (unsigned i = 0; i < SMMU_MAX_MAPS; ++i)
        {
          smmu_map_t* m = &sp->map[i];
          if (m->end != 0 && m->start >= va && m->end <= va + len)
            m->prot = (uint8_t)prot;
        }
    }
  smmu_tlb_flush_l ();
  smmu_port_unlock (s);
  return r;
}

int
smmu_sync (smmu_space_t* sp, uint32_t va, uint32_t len)
{
  if (sp == NULL || !range_ok (va, len))
    return SMMU_E_INVAL;
  int r = SMMU_OK;
  uint32_t s = smmu_port_lock ();
  for (uint32_t a = va; a < va + len; a += G.psize)
    {
      smmu_map_t* m = find_map (sp, a);
      smmu_pte_t* pte = &sp->pte[vpn_of (a)];
      if (m == NULL || m->kind != SMMU_MAP_BACKEND
          || (pte->flags & SMMU_PTE_PRESENT) == 0
          || (pte->flags & SMMU_PTE_DIRTY) == 0)
        continue;
      if (m->backend->write (m->backend, m->offset + (a - m->start),
                             frame_addr (pte->frame), G.psize)
          != SMMU_OK)
        {
          r = SMMU_E_IO;
          break;
        }
      pte->flags &= (uint8_t)~SMMU_PTE_DIRTY;
      G.st.backend_outs++;
    }
  smmu_port_unlock (s);
  return r;
}

static int
copy_api (smmu_space_t* sp, uint32_t va, void* buf, uint32_t len, bool write)
{
  int r = SMMU_OK;
  uint8_t* b = (uint8_t*)buf;
  while (len != 0 && r == SMMU_OK)
    {
      uint32_t chunk = G.psize - (va & G.pmask);
      if (chunk > len)
        chunk = len;
      uint32_t s = smmu_port_lock ();
      uint8_t* p;
      r = smmu_in_window (va) ? smmu_touch_l (sp, va, write, &p)
                              : SMMU_E_FAULT;
      if (r == SMMU_OK)
        {
          if (write)
            {
              excl_store_l (va, chunk);
              memcpy (p, b, chunk);
            }
          else
            memcpy (b, p, chunk);
        }
      smmu_port_unlock (s);
      va += chunk;
      b += chunk;
      len -= chunk;
    }
  return r;
}

int
smmu_read (smmu_space_t* sp, uint32_t va, void* dst, uint32_t len)
{
  return copy_api (sp, va, dst, len, false);
}

int
smmu_write (smmu_space_t* sp, uint32_t va, const void* src, uint32_t len)
{
  return copy_api (sp, va, (void*)src, len, true);
}

void*
smmu_pin (smmu_space_t* sp, uint32_t va, int write)
{
  if (!smmu_in_window (va))
    return NULL;
  uint32_t s = smmu_port_lock ();
  uint8_t* p = NULL;
  if (smmu_touch_l (sp, va, write != 0, &p) == SMMU_OK)
    {
      smmu_map_t* m;
      smmu_space_t* owner = resolve (sp, va, &m);
      G.cfg.frame_desc[owner->pte[vpn_of (va)].frame].pin++;
      if (write)
        excl_store_l (va & ~G.pmask, G.psize);
    }
  else
    p = NULL;
  smmu_port_unlock (s);
  return p;
}

void
smmu_unpin (smmu_space_t* sp, uint32_t va)
{
  if (!smmu_in_window (va))
    return;
  uint32_t s = smmu_port_lock ();
  smmu_map_t* m;
  smmu_space_t* owner = resolve (sp, va, &m);
  if (owner != NULL)
    {
      smmu_pte_t* pte = &owner->pte[vpn_of (va)];
      if ((pte->flags & SMMU_PTE_PRESENT)
          && G.cfg.frame_desc[pte->frame].pin != 0)
        G.cfg.frame_desc[pte->frame].pin--;
    }
  smmu_port_unlock (s);
}

void
smmu_space_destroy (smmu_space_t* sp)
{
  if (sp == NULL)
    return;
  for (unsigned i = 0; i < SMMU_MAX_MAPS; ++i)
    {
      smmu_map_t m = sp->map[i];
      if (m.end != 0)
        smmu_unmap (sp, m.start, m.end - m.start);
    }
  uint32_t s = smmu_port_lock ();
  for (unsigned c = 0; c < SMMU_MAX_CPUS; ++c)
    if (G.active[c] == sp)
      G.active[c] = NULL;
  smmu_tlb_flush_l ();
  smmu_port_unlock (s);
}

void
smmu_clrex (void)
{
  uint32_t s = smmu_port_lock ();
  smmu_excl_clear_l (smmu_port_cpu_id ());
  smmu_port_unlock (s);
}

void
smmu_get_stats (smmu_stats_t* out)
{
  uint32_t s = smmu_port_lock ();
  *out = G.st;
  smmu_port_unlock (s);
}

void
smmu_reset_stats (void)
{
  uint32_t s = smmu_port_lock ();
  memset (&G.st, 0, sizeof G.st);
  smmu_port_unlock (s);
}

uint32_t
smmu_free_frames (void)
{
  return G.free_frames;
}

uint32_t
smmu_free_slots (void)
{
  uint32_t n = 0;
  uint32_t s = smmu_port_lock ();
  for (uint32_t i = 0; i < G.nslots; ++i)
    if ((G.cfg.swap_bitmap[i / 32u] & (1u << (i % 32u))) == 0)
      ++n;
  smmu_port_unlock (s);
  return n;
}

/* ------------------------------------------------------------------------- */
/* Default port hooks (weak). */

__attribute__ ((weak)) unsigned
smmu_port_cpu_id (void)
{
  return 0;
}

static volatile uint32_t smmu_lock_word;

__attribute__ ((weak)) uint32_t
smmu_port_lock (void)
{
  uint32_t pm;
  __asm__ volatile ("mrs %0, primask\n\tcpsid i" : "=r"(pm)::"memory");
  for (;;)
    {
      uint32_t v, fail = 1;
      __asm__ volatile ("ldrex %0, [%1]" : "=r"(v) : "r"(&smmu_lock_word));
      if (v == 0)
        __asm__ volatile ("strex %0, %2, [%1]"
                          : "=&r"(fail)
                          : "r"(&smmu_lock_word), "r"(1u)
                          : "memory");
      if (fail == 0)
        break;
    }
  __asm__ volatile ("dmb" ::: "memory");
  return pm;
}

__attribute__ ((weak)) void
smmu_port_unlock (uint32_t state)
{
  __asm__ volatile ("dmb" ::: "memory");
  smmu_lock_word = 0;
  __asm__ volatile ("dsb\n\tmsr primask, %0" ::"r"(state) : "memory");
}

__attribute__ ((weak)) smmu_space_t*
smmu_port_current_space (void)
{
  return G.active[smmu_port_cpu_id ()];
}

__attribute__ ((weak)) void
smmu_port_panic (const smmu_fault_info_t* info, const char* why)
{
  (void)why;
  if (info != NULL)
    smmu_last_fault = *info;
  __asm__ volatile ("cpsid i" ::: "memory");
  for (;;)
    __asm__ volatile ("bkpt 0");
}

__attribute__ ((weak)) smmu_segv_action_t
smmu_segv_hook (const smmu_fault_info_t* info)
{
  (void)info;
  return SMMU_SEGV_PANIC;
}

__attribute__ ((weak)) void
smmu_memmanage_unhandled (void)
{
  smmu_port_panic (NULL, "MemManage fault outside the smmu window");
}

__attribute__ ((weak)) void
smmu_hardfault_unhandled (void)
{
  smmu_port_panic (NULL, "HardFault");
}
