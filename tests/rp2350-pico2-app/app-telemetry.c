/*
 * app-telemetry.c - App 2 (No-PSRAM Pico 2): Multi-Tenant Isolated Telemetry
 *                   KV Database with 12.1 MB Virtual Overcommit!
 *
 * Two isolated tenants ("edge-A" and "edge-B") each have their own private
 * smmu_space_t mapping the EXACT SAME virtual addresses:
 *   0x60000000  6144 KB (6 MB) sparse time-series arena (over-committed)
 *   0x60600000     4 KB        unmapped guard gap (catches arena overrun)
 *   0x60601000    64 KB        open-addressed KV sensor index (2048 x 32 B)
 *
 * Combined virtual reservation = 12,416 KB (12.125 MB) — 24x larger than
 * SRAM and 3x larger than the Pico 2's 4 MB Flash, with ZERO PSRAM!
 * Because swap == NULL, only dirty pages actually touched stay resident in
 * the SRAM frame pool while the shared 64 KB Flash calibration table at
 * 0x607E0000 demand-pages cleanly into the remaining SRAM frames.
 */

#include "app.h"

#include <string.h>

#define LOG_VA             (APP_WIN_TENANT + 0x000000u)
#define LOG_SIZE           (6u << 20) /* 6 MB reserved per tenant (12 MB total) */
#define GUARD_VA           (APP_WIN_TENANT + 0x600000u) /* 4 KB unmapped guard */
#define KV_VA              (APP_WIN_TENANT + 0x601000u)
#define KV_SIZE            (64u << 10) /* 64 KB KV index per tenant */

#define LOG_CAP            (LOG_SIZE / 16u) /* 393,216 records per tenant */
#define SPARSE_CHECKPOINTS 8u
#define KV_SLOTS           (KV_SIZE / 32u) /* 2048 slots */
#define MAX_SENSORS        16u
#define SAMPLES_PER_TENANT 512u

typedef struct log_rec
{
  uint32_t seq;
  uint32_t sensor_id;
  int32_t raw;
  int32_t calibrated_q16;
} log_rec_t; /* 16 bytes */

typedef struct kv_slot
{
  int64_t sum_cal;
  uint32_t key; /* sensor_id + 1; 0 = empty */
  uint32_t count;
  int32_t last_cal;
  int32_t min_cal;
  int32_t max_cal;
  uint32_t pad;
} kv_slot_t; /* 32 bytes */

_Static_assert (sizeof (kv_slot_t) == 32u, "kv_slot_t must be 32 bytes");

typedef struct tenant_meta
{
  uint32_t log_used;
  uint32_t keys_inserted;
} tenant_meta_t;

static smmu_space_t s_space_a, s_space_b;
static smmu_pte_t s_pte_a[APP_WIN_SIZE >> PAGE_SHIFT];
static smmu_pte_t s_pte_b[APP_WIN_SIZE >> PAGE_SHIFT];

static inline uint32_t
hash32 (uint32_t x)
{
  x ^= x >> 16;
  x *= 0x7FEB352Du;
  x ^= x >> 15;
  x *= 0x846CA68Bu;
  x ^= x >> 16;
  return x;
}

static void
tenant_ingest (tenant_meta_t* meta, uint32_t seq, uint32_t sensor_id,
               uint32_t adc_code)
{
  const volatile int32_t* cal = (const volatile int32_t*)APP_WIN_SHARED_CAL;
  int32_t val_q16 = cal[adc_code & 16383u];

  log_rec_t* log = (log_rec_t*)LOG_VA;
  uint32_t idx = meta->log_used++;
  log[idx].seq = seq;
  log[idx].sensor_id = sensor_id;
  log[idx].raw = (int32_t)adc_code;
  log[idx].calibrated_q16 = val_q16;

  kv_slot_t* kv = (kv_slot_t*)KV_VA;
  uint32_t key = sensor_id + 1u;
  uint32_t slot = hash32 (key) & (KV_SLOTS - 1u);
  for (uint32_t probe = 0; probe < KV_SLOTS; ++probe)
    {
      kv_slot_t* e = &kv[(slot + probe) & (KV_SLOTS - 1u)];
      uint32_t ek = e->key;
      if (ek == 0)
        {
          e->key = key;
          e->count = 1;
          e->last_cal = val_q16;
          e->min_cal = val_q16;
          e->max_cal = val_q16;
          e->sum_cal = val_q16;
          meta->keys_inserted++;
          return;
        }
      if (ek == key)
        {
          e->count++;
          e->last_cal = val_q16;
          if (val_q16 < e->min_cal)
            e->min_cal = val_q16;
          if (val_q16 > e->max_cal)
            e->max_cal = val_q16;
          e->sum_cal += val_q16;
          return;
        }
    }
}

static const kv_slot_t*
tenant_lookup (uint32_t sensor_id)
{
  const kv_slot_t* kv = (const kv_slot_t*)KV_VA;
  uint32_t key = sensor_id + 1u;
  uint32_t slot = hash32 (key) & (KV_SLOTS - 1u);
  for (uint32_t probe = 0; probe < KV_SLOTS; ++probe)
    {
      const kv_slot_t* e = &kv[(slot + probe) & (KV_SLOTS - 1u)];
      uint32_t ek = e->key;
      if (ek == 0)
        return NULL;
      if (ek == key)
        return e;
    }
  return NULL;
}

static const app_pack_entry_t*
find_entry (const app_pack_header_t* h, const char* name)
{
  for (uint32_t i = 0; i < h->count; ++i)
    if (strncmp (h->e[i].name, name, 16) == 0)
      return &h->e[i];
  return NULL;
}

void
app_telemetry_db (const smmu_backend_t* flash_be, uint32_t pack_size)
{
  aprintf ("\n[App 2] Multi-Tenant Isolated Telemetry KV DB (12.1 MB "
           "Overcommit, No PSRAM)\n");
  smmu_space_t* g = smmu_global_space ();

  uint32_t pack_span = (pack_size + 0xFFFu) & ~0xFFFu;
  APP_CHECK_EQ (smmu_map (g, APP_WIN_PACK_RO, pack_span, SMMU_PROT_READ,
                          SMMU_MAP_COPY, NULL, flash_be, 0),
                SMMU_OK);
  const app_pack_header_t* hdr = (const app_pack_header_t*)APP_WIN_PACK_RO;
  const app_pack_entry_t* cal = find_entry (hdr, "calib.q16");
  APP_CHECK (cal != NULL);
  if (cal == NULL)
    return;
  uint32_t cal_off = cal->offset;
  uint32_t cal_size = cal->size;
  APP_CHECK_EQ (smmu_unmap (g, APP_WIN_PACK_RO, pack_span), SMMU_OK);

  APP_CHECK_EQ (smmu_map (g, APP_WIN_SHARED_CAL, cal_size, SMMU_PROT_READ,
                          SMMU_MAP_COPY, NULL, flash_be, cal_off),
                SMMU_OK);

  APP_CHECK_EQ (smmu_space_init (&s_space_a, s_pte_a, "edge-A"), SMMU_OK);
  APP_CHECK_EQ (smmu_space_init (&s_space_b, s_pte_b, "edge-B"), SMMU_OK);

  smmu_space_t* spaces[2] = { &s_space_a, &s_space_b };
  for (int i = 0; i < 2; ++i)
    {
      APP_CHECK_EQ (smmu_map (spaces[i], LOG_VA, LOG_SIZE, SMMU_PROT_RW,
                              SMMU_MAP_ANON, NULL, NULL, 0),
                    SMMU_OK);
      APP_CHECK_EQ (smmu_map (spaces[i], KV_VA, KV_SIZE, SMMU_PROT_RW,
                              SMMU_MAP_ANON, NULL, NULL, 0),
                    SMMU_OK);
    }

  tenant_meta_t meta_a = { 0 }, meta_b = { 0 };
  uint32_t frames_before = smmu_free_frames ();

  smmu_reset_stats ();
  uint32_t t0 = app_cycles ();
  for (uint32_t i = 0; i < SAMPLES_PER_TENANT; ++i)
    {
      uint32_t sid = i & (MAX_SENSORS - 1u);
      uint32_t adc_a = (sid * 19u + i * 3u) & 4095u;
      uint32_t adc_b = 12288u + ((sid * 31u + i * 5u) & 4095u);

      smmu_activate (&s_space_a);
      tenant_ingest (&meta_a, i, sid, adc_a);

      smmu_activate (&s_space_b);
      tenant_ingest (&meta_b, i, sid, adc_b);
    }

  /* Write 8 sparse checkpoints spanning the full 6 MB arena of EACH tenant
   * (up to the final record at +6 MB - 16 B) with zero PSRAM! */
  for (uint32_t c = 0; c < SPARSE_CHECKPOINTS; ++c)
    {
      uint32_t idx = (c + 1u == SPARSE_CHECKPOINTS)
                         ? (LOG_CAP - 1u)
                         : ((c + 1u) * (LOG_CAP / SPARSE_CHECKPOINTS) - 1u);
      smmu_activate (&s_space_a);
      ((log_rec_t*)LOG_VA)[idx] = (log_rec_t){
        .seq = 0xA0000000u | c,
        .sensor_id = idx,
        .raw = (int32_t)c,
        .calibrated_q16 = (int32_t)(0x100000u + c),
      };
      smmu_activate (&s_space_b);
      ((log_rec_t*)LOG_VA)[idx] = (log_rec_t){
        .seq = 0xB0000000u | c,
        .sensor_id = idx,
        .raw = (int32_t)(c + 100u),
        .calibrated_q16 = (int32_t)(0x200000u + c),
      };
    }

  uint32_t us_ingest = app_us_from_cycles (app_cycles () - t0);
  smmu_stats_t st;
  smmu_get_stats (&st);

  uint32_t used_frames = frames_before - smmu_free_frames ();
  uint32_t ps_kb = smmu_page_size () / 1024u;
  uint32_t used_kb = used_frames * ps_kb;
  uint32_t reserved_kb = 2u * ((LOG_SIZE + KV_SIZE) / 1024u);
  aprintf ("  1) interleaved ingest (2 tenants x %u recs + 6 MB sparse): "
           "%lu ms (%lu us/rec, %lu faults)\n",
           (unsigned)SAMPLES_PER_TENANT, (unsigned long)(us_ingest / 1000u),
           (unsigned long)(us_ingest / (2u * SAMPLES_PER_TENANT)),
           (unsigned long)st.faults);
  aprintf ("  2) overcommit (no PSRAM!): %lu KB (12.1 MB) reserved, "
           "only %lu KB SRAM (%lu frames) used, 0 swap\n",
           (unsigned long)reserved_kb, (unsigned long)used_kb,
           (unsigned long)used_frames);
  APP_CHECK (reserved_kb > 12000u);
  APP_CHECK_EQ (st.swap_outs, 0);

  /* Verify complete isolation across both tenants (KV + all 6 MB sparse
   * checkpoints). */
  uint32_t bad_a = 0, bad_b = 0;
  smmu_activate (&s_space_a);
  const volatile int32_t* cal_ptr = (const volatile int32_t*)APP_WIN_SHARED_CAL;
  int32_t mid_cal = cal_ptr[8192];
  for (uint32_t sid = 0; sid < MAX_SENSORS; ++sid)
    {
      const kv_slot_t* e = tenant_lookup (sid);
      if (e == NULL || e->count != (SAMPLES_PER_TENANT / MAX_SENSORS)
          || e->max_cal >= mid_cal)
        bad_a++;
    }
  for (uint32_t c = 0; c < SPARSE_CHECKPOINTS; ++c)
    {
      uint32_t idx = (c + 1u == SPARSE_CHECKPOINTS)
                         ? (LOG_CAP - 1u)
                         : ((c + 1u) * (LOG_CAP / SPARSE_CHECKPOINTS) - 1u);
      const log_rec_t* r = &((const log_rec_t*)LOG_VA)[idx];
      if (r->seq != (0xA0000000u | c) || r->sensor_id != idx)
        bad_a++;
    }
  smmu_activate (&s_space_b);
  for (uint32_t sid = 0; sid < MAX_SENSORS; ++sid)
    {
      const kv_slot_t* e = tenant_lookup (sid);
      if (e == NULL || e->count != (SAMPLES_PER_TENANT / MAX_SENSORS)
          || e->min_cal <= mid_cal)
        bad_b++;
    }
  for (uint32_t c = 0; c < SPARSE_CHECKPOINTS; ++c)
    {
      uint32_t idx = (c + 1u == SPARSE_CHECKPOINTS)
                         ? (LOG_CAP - 1u)
                         : ((c + 1u) * (LOG_CAP / SPARSE_CHECKPOINTS) - 1u);
      const log_rec_t* r = &((const log_rec_t*)LOG_VA)[idx];
      if (r->seq != (0xB0000000u | c) || r->sensor_id != idx)
        bad_b++;
    }
  APP_CHECK_EQ (meta_a.keys_inserted, MAX_SENSORS);
  APP_CHECK_EQ (meta_b.keys_inserted, MAX_SENSORS);
  APP_CHECK_EQ (bad_a, 0);
  APP_CHECK_EQ (bad_b, 0);
  uint32_t mid_int = (uint32_t)(mid_cal >> 16);
  uint32_t mid_dec = (((uint32_t)mid_cal & 0xFFFFu) * 10u) >> 16;
  aprintf ("  3) isolation verified: edge-A (all < %lu.%lu C) vs edge-B "
           "(all > %lu.%lu C) at same VA 0x%08lx\n",
           (unsigned long)mid_int, (unsigned long)mid_dec,
           (unsigned long)mid_int, (unsigned long)mid_dec,
           (unsigned long)KV_VA);

  /* Guard page overrun + shared read-only calibration write protection. */
  int32_t orig_cal0 = cal_ptr[16];
  app_set_fault_capture (true, NULL);
  *(volatile uint32_t*)GUARD_VA = 0xDEADBEEFu;
  APP_CHECK_EQ (app_fault_capture_count (), 1);
  APP_CHECK_EQ (app_fault_capture_last ().reason, SMMU_FAULT_UNMAPPED);
  APP_CHECK_EQ (app_fault_capture_last ().va, GUARD_VA);

  *(volatile int32_t*)(APP_WIN_SHARED_CAL + 64u) = 0x12345678;
  APP_CHECK_EQ (app_fault_capture_count (), 2);
  APP_CHECK_EQ (app_fault_capture_last ().reason, SMMU_FAULT_PROT);
  APP_CHECK_EQ (app_fault_capture_last ().va, APP_WIN_SHARED_CAL + 64u);
  app_set_fault_capture (false, NULL);
  APP_CHECK_EQ ((uint32_t)cal_ptr[16], (uint32_t)orig_cal0);
  aprintf ("  4) guard page (0x%08lx) & RO calib write trapped: ok\n",
           (unsigned long)GUARD_VA);

  smmu_activate (NULL);
  smmu_space_destroy (&s_space_a);
  smmu_space_destroy (&s_space_b);
  APP_CHECK_EQ (smmu_unmap (g, APP_WIN_SHARED_CAL, cal_size), SMMU_OK);
}
