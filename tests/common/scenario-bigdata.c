/*
 * scenario-bigdata.c - scenario 3: data larger than SRAM, backed by the
 * PSRAM swap.
 *
 * An anonymous mapping several times larger than the SRAM frame pool holds:
 *
 *  a) a plain array, filled and checked sequentially and at random: the
 *     simplest "large buffer" use; every access is emulated;
 *  b) the same array processed page by page through smmu_pin(): what code
 *     with a hot loop does (tier B), for comparison;
 *  c) a chained hash table whose nodes and buckets live in the window and
 *     point to each other with ordinary C pointers: unchanged C code over
 *     a data structure that does not fit in SRAM.
 *
 * Everything is checked, and the swap counters must show that the data
 * really went out to swap and came back.
 */

#include "test.h"

#include <smmu/smmu.h>

#include <stddef.h>
#include <string.h>

static uint32_t
mix (uint32_t x)
{
  x ^= x >> 16;
  x *= 0x7FEB352Du;
  x ^= x >> 15;
  x *= 0x846CA68Bu;
  x ^= x >> 16;
  return x;
}

static void
print_stats (const char* what)
{
  smmu_stats_t st;
  smmu_get_stats (&st);
  tprintf ("  %s: %lu faults, %lu page-ins (%lu zero, %lu from swap), "
           "%lu swap writes\n",
           what, (unsigned long)st.faults, (unsigned long)st.page_ins,
           (unsigned long)st.zero_fills, (unsigned long)st.swap_ins,
           (unsigned long)st.swap_outs);
}

/* --- a) and b): an array. ------------------------------------------------ */

static void
array_test (uint32_t win, uint32_t size)
{
  volatile uint32_t* a = (volatile uint32_t*)win;
  uint32_t n = size / 4;
  smmu_stats_t st;
  uint32_t t;

  smmu_reset_stats ();
  t = tcycles ();
  for (uint32_t i = 0; i < n; ++i)
    a[i] = mix (i);
  t = tcycles () - t;
  tprint_time ("  fill, emulated (per word)", t, n);

  uint32_t bad = 0;
  t = tcycles ();
  for (uint32_t i = 0; i < n; ++i)
    if (a[i] != mix (i))
      bad++;
  t = tcycles () - t;
  CHECK_EQ (bad, 0);
  tprint_time ("  sequential check, emulated (per word)", t, n);

  uint32_t seed = 1;
  bad = 0;
  t = tcycles ();
  for (uint32_t k = 0; k < 4000; ++k)
    {
      seed = mix (seed + k);
      uint32_t i = seed % n;
      if (a[i] != mix (i))
        bad++;
    }
  t = tcycles () - t;
  CHECK_EQ (bad, 0);
  tprint_time ("  random check, emulated (per word)", t, 4000);
  print_stats ("array");
  smmu_get_stats (&st);
  CHECK (st.swap_outs > 0);
  CHECK (st.swap_ins > 0);

  /* Tier B: the same work page by page through smmu_pin(). */
  uint32_t ps = smmu_page_size ();
  smmu_space_t* g = smmu_global_space ();
  smmu_reset_stats ();
  t = tcycles ();
  for (uint32_t off = 0; off < size; off += ps)
    {
      uint32_t* p = (uint32_t*)smmu_pin (g, win + off, 1);
      if (p == NULL)
        {
          CHECK (p != NULL);
          return;
        }
      uint32_t base = off / 4;
      for (uint32_t i = 0; i < ps / 4; ++i)
        p[i] = mix (base + i) ^ 0xFFFFFFFFu;
      smmu_unpin (g, win + off);
    }
  t = tcycles () - t;
  tprint_time ("  fill, pinned (per word)", t, n);
  bad = 0;
  t = tcycles ();
  for (uint32_t off = 0; off < size; off += ps)
    {
      const uint32_t* p = (const uint32_t*)smmu_pin (g, win + off, 0);
      uint32_t base = off / 4;
      for (uint32_t i = 0; i < ps / 4; ++i)
        if (p[i] != (mix (base + i) ^ 0xFFFFFFFFu))
          bad++;
      smmu_unpin (g, win + off);
    }
  t = tcycles () - t;
  CHECK_EQ (bad, 0);
  tprint_time ("  check, pinned (per word)", t, n);
  print_stats ("array pinned");

  /* Emulated and pinned views agree. */
  CHECK_EQ (a[n / 3], mix (n / 3) ^ 0xFFFFFFFFu);
  CHECK_EQ (a[n - 1], mix (n - 1) ^ 0xFFFFFFFFu);
}

/* --- c): a hash table with chained nodes. -------------------------------- */

typedef struct node
{
  struct node* next;
  uint32_t key;
  uint32_t value;
  char tag[20];
} node_t;

typedef struct table
{
  node_t** bucket;
  uint32_t nbuckets;
  node_t* pool; /* nodes are taken from here in order */
  uint32_t used, capacity;
} table_t;

static node_t*
table_insert (table_t* t, uint32_t key, uint32_t value)
{
  if (t->used == t->capacity)
    return NULL;
  node_t* n = &t->pool[t->used++];
  uint32_t b = mix (key) % t->nbuckets;
  n->key = key;
  n->value = value;
  /* A short text, with the C library writing into the window. */
  strcpy (n->tag, "key-");
  for (int i = 0; i < 8; ++i)
    n->tag[4 + i] = "0123456789abcdef"[(key >> (28 - 4 * i)) & 15];
  n->tag[12] = 0;
  n->next = t->bucket[b];
  t->bucket[b] = n;
  return n;
}

static node_t*
table_find (const table_t* t, uint32_t key)
{
  for (node_t* n = t->bucket[mix (key) % t->nbuckets]; n != NULL;
       n = n->next)
    if (n->key == key)
      return n;
  return NULL;
}

static void
hash_test (uint32_t win, uint32_t size)
{
  /* The table header in SRAM; buckets and nodes in the window. */
  table_t t;
  t.nbuckets = size / 64 / sizeof (node_t*);
  t.bucket = (node_t**)win;
  t.pool = (node_t*)(win + t.nbuckets * sizeof (node_t*));
  t.capacity = (size - t.nbuckets * sizeof (node_t*)) / sizeof (node_t);
  t.used = 0;
  uint32_t keys = t.capacity;
  /* The buckets read as NULL: the mapping is zero filled. */

  smmu_reset_stats ();
  uint32_t c0 = tcycles ();
  for (uint32_t i = 0; i < keys; ++i)
    if (table_insert (&t, mix (i * 7919u + 1), i) == NULL)
      break;
  uint32_t c1 = tcycles ();
  CHECK_EQ (t.used, keys);
  tprintf ("  hash table: %lu buckets, %lu nodes of %u bytes, %lu KB\n",
           (unsigned long)t.nbuckets, (unsigned long)t.used,
           (unsigned)sizeof (node_t), (unsigned long)(size / 1024));
  tprint_time ("  insert", c1 - c0, keys);

  uint32_t bad = 0, seed = 99;
  c0 = tcycles ();
  for (uint32_t k = 0; k < 3000; ++k)
    {
      seed = mix (seed ^ k);
      uint32_t i = seed % keys;
      node_t* n = table_find (&t, mix (i * 7919u + 1));
      if (n == NULL || n->value != i || n->tag[0] != 'k')
        bad++;
    }
  c1 = tcycles ();
  CHECK_EQ (bad, 0);
  tprint_time ("  random lookup", c1 - c0, 3000);

  /* Keys that may not be there: whatever is found must match. */
  bad = 0;
  for (uint32_t k = 0; k < 200; ++k)
    {
      uint32_t key = mix (k * 7919u + 1) ^ 0x80000000u;
      node_t* n = table_find (&t, key);
      if (n != NULL && n->key != key)
        bad++;
    }
  CHECK_EQ (bad, 0);

  /* Every node, walking all chains: the full structure is intact. */
  uint32_t count = 0;
  uint64_t vsum = 0;
  for (uint32_t b = 0; b < t.nbuckets; ++b)
    for (node_t* n = t.bucket[b]; n != NULL; n = n->next)
      {
        count++;
        vsum += n->value;
      }
  CHECK_EQ (count, keys);
  CHECK ((uint32_t)vsum == (uint32_t)((uint64_t)keys * (keys - 1) / 2));
  print_stats ("hash table");
}

void
scenario_bigdata (uint32_t win, uint32_t size)
{
  tprintf ("\n[scenario 3] %lu KB of data, %lu KB of SRAM frames, "
           "PSRAM swap\n",
           (unsigned long)(size / 1024),
           (unsigned long)(smmu_free_frames () * smmu_page_size () / 1024));
  smmu_space_t* g = smmu_global_space ();
  uint32_t slots0 = smmu_free_slots ();

  CHECK_EQ (smmu_map (g, win, size, SMMU_PROT_RW, SMMU_MAP_ANON, 0, 0, 0),
            SMMU_OK);
  tprintf (" a/b) array of %lu words\n", (unsigned long)(size / 4));
  array_test (win, size);
  CHECK_EQ (smmu_unmap (g, win, size), SMMU_OK);
  CHECK_EQ (smmu_free_slots (), slots0);

  CHECK_EQ (smmu_map (g, win, size, SMMU_PROT_RW, SMMU_MAP_ANON, 0, 0, 0),
            SMMU_OK);
  tprintf (" c) chained hash table\n");
  hash_test (win, size);
  CHECK_EQ (smmu_unmap (g, win, size), SMMU_OK);
  CHECK_EQ (smmu_free_slots (), slots0);
}
