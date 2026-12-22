/*
 * data.cpp - the big-data part: 65,536 records (2 MB) in VMEM, worked on
 * in 4 KB blocks (sys_vread / sys_vwrite: one page lookup per block,
 * not one trap per access).
 *
 *   1. fill: generate the records block by block; keep per-key reference
 *      totals and the CRC of all records;
 *   2. scan: read them back: the CRC again, and per-key totals in a hash
 *      map, compared with the reference;
 *   3. external sort by (key, id): sorted runs of 4,096 pairs written to
 *      VMEM, then a 16-way merge into another VMEM area; checked sorted,
 *      and a sample checked against the records.
 */
#include "bc.h"
#include "bigcpp.h"
#include "containers.h"

namespace
{
struct Rec
{
  uint32_t id, key, cents, flags;
  char     name[16];
};
static_assert (sizeof (Rec) == 32, "a record is 32 bytes");

struct Pair
{
  uint32_t key, id;
};
inline bool
pair_less (const Pair& a, const Pair& b)
{
  return a.key != b.key ? a.key < b.key : a.id < b.id;
}

struct Agg
{
  uint32_t count = 0, sum = 0;
};

constexpr uint32_t kRecs = 65536, kKeys = 1000, kPerBlk = 4096 / sizeof (Rec);
constexpr uint32_t kRun = 4096, kRuns = kRecs / kRun, kIn = 64, kOut = 512;

uint8_t*
va (void* base, uint32_t off)
{
  return static_cast<uint8_t*> (base) + off;
}
} // namespace

int
part_data (unsigned* checks)
{
  int       bad  = 0;
  uint8_t*  recs = static_cast<uint8_t*> (sys_vmalloc (kRecs * sizeof (Rec)));
  uint8_t*  runs = static_cast<uint8_t*> (sys_vmalloc (kRecs * sizeof (Pair)));
  uint8_t*  out  = static_cast<uint8_t*> (sys_vmalloc (kRecs * sizeof (Pair)));
  if (!check ("VMEM: 3 MB allocated", recs && runs && out, 1, checks))
    {
      Vec<uint32_t> cnt, sum;
      cnt.resize (kKeys);
      sum.resize (kKeys);
      Rec*     blk = new Rec[kPerBlk];
      Rng      rng (2024);
      uint32_t crc = 0;

      /* 1. fill */
      for (uint32_t b = 0; b < kRecs / kPerBlk; ++b)
        {
          for (uint32_t k = 0; k < kPerBlk; ++k)
            {
              Rec& r  = blk[k];
              r.id    = b * kPerBlk + k;
              r.key   = rng.next () % kKeys;
              r.cents = rng.next () % 100000;
              r.flags = r.cents & 7u;
              snprintf (r.name, sizeof r.name, "item%06lu", (unsigned long)r.id);
              cnt[r.key]++;
              sum[r.key] += r.cents;
            }
          crc = bc::crc32 (blk, 4096, crc);
          sys_vwrite (va (recs, b * 4096), blk, 4096);
        }

      /* 2. scan (the hash map is freed before the sort) */
      {
        HashMap<uint32_t, Agg> agg;
        uint32_t               crc2 = 0;
        for (uint32_t b = 0; b < kRecs / kPerBlk; ++b)
          {
            sys_vread (va (recs, b * 4096), blk, 4096);
            crc2 = bc::crc32 (blk, 4096, crc2);
            for (uint32_t k = 0; k < kPerBlk; ++k)
              {
                Agg& a = agg[blk[k].key];
                a.count++;
                a.sum += blk[k].cents;
              }
          }
        bad += check ("data: the records read back from VMEM (CRC-32 of 2 MB)", crc2, crc, checks);
        uint32_t wrong = 0;
        for (uint32_t k = 0; k < kKeys; ++k)
          {
            const Agg* a = agg.find (k);
            if (cnt[k] != 0 && (a == nullptr || a->count != cnt[k] || a->sum != sum[k]))
              wrong++;
          }
        bad += check ("data: per-key totals in a hash map = the reference", wrong, 0, checks);
      }

      /* 3. external sort: runs */
      Pair* run = new Pair[kRun];
      for (uint32_t r = 0; r < kRuns; ++r)
        {
          for (uint32_t b = 0; b < kRun / kPerBlk; ++b)
            {
              sys_vread (va (recs, (r * kRun + b * kPerBlk) * sizeof (Rec)), blk, 4096);
              for (uint32_t k = 0; k < kPerBlk; ++k)
                run[b * kPerBlk + k] = Pair{ blk[k].key, blk[k].id };
            }
          sort (run, kRun, pair_less);
          sys_vwrite (va (runs, r * kRun * sizeof (Pair)), run, kRun * sizeof (Pair));
        }
      delete[] run;

      /* merge: kIn pairs buffered per run, kOut pairs per output block */
      Pair*    in   = new Pair[kRuns * kIn];
      Pair*    ob   = new Pair[kOut];
      uint32_t pos[kRuns], fill[kRuns], at[kRuns];
      for (uint32_t r = 0; r < kRuns; ++r)
        {
          pos[r]  = 0; /* pairs of run r taken so far */
          fill[r] = 0; /* pairs in its buffer */
          at[r]   = 0; /* next pair in its buffer */
        }
      uint32_t nout = 0, nob = 0, unsorted = 0;
      Pair     last{ 0, 0 };
      for (;;)
        {
          int best = -1;
          for (uint32_t r = 0; r < kRuns; ++r)
            {
              if (at[r] == fill[r] && pos[r] < kRun)
                {
                  const uint32_t n = (kRun - pos[r]) < kIn ? kRun - pos[r] : kIn;
                  sys_vread (va (runs, (r * kRun + pos[r]) * sizeof (Pair)), in + r * kIn,
                             n * sizeof (Pair));
                  pos[r] += n;
                  fill[r] = n;
                  at[r]   = 0;
                }
              if (at[r] < fill[r]
                  && (best < 0 || pair_less (in[r * kIn + at[r]], in[uint32_t (best) * kIn + at[best]])))
                best = int (r);
            }
          if (best < 0)
            break;
          const Pair p = in[uint32_t (best) * kIn + at[best]++];
          if (nout > 0 && pair_less (p, last))
            unsorted++;
          last      = p;
          ob[nob++] = p;
          nout++;
          if (nob == kOut)
            {
              sys_vwrite (va (out, (nout - nob) * sizeof (Pair)), ob, nob * sizeof (Pair));
              nob = 0;
            }
        }
      delete[] in;
      bad += check ("data: external sort: 16 runs merged, every pair out", nout, kRecs, checks);
      bad += check ("data: external sort: in (key, id) order", unsorted, 0, checks);

      /* a sample: every 64th sorted pair against its record */
      uint32_t mism = 0;
      for (uint32_t i = 0; i < kRecs; i += 64)
        {
          Pair p;
          Rec  r;
          sys_vread (va (out, i * sizeof (Pair)), &p, sizeof p);
          sys_vread (va (recs, p.id * sizeof (Rec)), &r, sizeof r);
          char name[16];
          snprintf (name, sizeof name, "item%06lu", (unsigned long)p.id);
          if (r.id != p.id || r.key != p.key || strcmp (r.name, name) != 0)
            mism++;
        }
      bad += check ("data: 1,024 sorted pairs match their records", mism, 0, checks);
      delete[] ob;
      delete[] blk;
    }
  else
    bad++;
  if (out)
    sys_vfree (out);
  if (runs)
    sys_vfree (runs);
  if (recs)
    sys_vfree (recs);
  return bad;
}
