/*
 * app-synth.c - App 3: 48 kHz Polyphonic Flash-Wavetable Synth (Tier B vs C)
 *                      & Software Memory Watchpoint Debugger (Tier C).
 *
 * Part A (Audio DSP):
 *   Maps a 512 KB flash wavetable bank (8 waveforms x 32768 Q15 samples) via
 *   the MMU and renders 100 ms of 48 kHz audio (4800 samples, 4 simultaneous
 *   voices across 4 different waveforms = 256 KB active wavetables > SRAM
 *   frame pool):
 *     - Tier C: direct emulated reads through ordinary C pointers;
 *     - Tier B: page-pinned reads via smmu_pin() into an SRAM audio buffer;
 *     - Verifies bit-exact PCM match and measures real-time CPU load (%).
 *
 * Part B (Software Watchpoints):
 *   Places a live control struct into a virtual page, arms a write watchpoint
 *   via SMMU_PROT_READ + smmu_segv_hook(), and logs every attempted write
 *   (exact VA, struct field offset, faulting PC, Thumb instruction) — giving
 *   unlimited watchpoints beyond the M33's 4 hardware DWT comparators.
 */

#include "app.h"

#include <string.h>

#define SAMPLE_RATE  48000u
#define RENDER_MS    100u
#define TOTAL_SAMP   ((SAMPLE_RATE * RENDER_MS) / 1000u) /* 4800 samples */
#define BLOCK_SAMP   160u                                /* 3.33 ms blocks */
#define WAVE_LEN     16384u
#define WAVE_BYTES   (WAVE_LEN * 2u) /* 32 KB per waveform (16 in 512 KB) */
#define NVOICES      4u

typedef struct voice
{
  uint32_t wave_idx;
  uint32_t phase; /* Q14.18 fixed point: top 14 bits = 0..16383 sample index */
  uint32_t step;  /* phase increment per 48 kHz sample */
  int32_t gain;   /* Q15 gain */
} voice_t;

static int16_t s_pcm_c[TOTAL_SAMP];
static int16_t s_pcm_b[TOTAL_SAMP];

static const app_pack_entry_t*
find_entry (const app_pack_header_t* h, const char* name)
{
  for (uint32_t i = 0; i < h->count; ++i)
    if (strncmp (h->e[i].name, name, 16) == 0)
      return &h->e[i];
  return NULL;
}

static void
init_chord (voice_t v[NVOICES])
{
  /* C-major-7 chord (C4, E4, G4, B4) across 4 distinct flash waveforms:
   * step = round(freq / 48000 * 2^32). */
  v[0] = (voice_t){ .wave_idx = 0, .phase = 0, .step = 23409282u, .gain = 8192 };
  v[1] = (voice_t){ .wave_idx = 4, .phase = 0, .step = 29493860u, .gain = 7168 };
  v[2] = (voice_t){ .wave_idx = 5, .phase = 0, .step = 35074348u, .gain = 7168 };
  v[3] = (voice_t){ .wave_idx = 7, .phase = 0, .step = 44190910u, .gain = 6144 };
}

/* Tier C: transparent C pointers directly into the flash-paged wavetables. */
static void
render_tier_c (uint32_t wave_base_va, voice_t v[NVOICES], int16_t* out,
               uint32_t n)
{
  for (uint32_t i = 0; i < n; ++i)
    {
      int32_t acc = 0;
      for (unsigned k = 0; k < NVOICES; ++k)
        {
          const volatile int16_t* w
              = (const volatile int16_t*)(wave_base_va
                                          + v[k].wave_idx * WAVE_BYTES);
          uint32_t idx = v[k].phase >> 18;
          acc += ((int32_t)w[idx] * v[k].gain) >> 15;
          v[k].phase += v[k].step;
        }
      if (acc > 32767)
        acc = 32767;
      else if (acc < -32768)
        acc = -32768;
      out[i] = (int16_t)acc;
    }
}

/* Tier B: pin one wavetable page at a time per voice, render inner loop at
 * native SRAM speed (zero faults). */
static void
render_tier_b (uint32_t wave_base_va, voice_t v[NVOICES], int16_t* out,
               uint32_t n)
{
  smmu_space_t* g = smmu_global_space ();
  uint32_t ps = smmu_page_size ();
  uint32_t pmask = ps - 1u;
  static int32_t mix[BLOCK_SAMP];

  for (uint32_t blk = 0; blk < n; blk += BLOCK_SAMP)
    {
      uint32_t cnt = (n - blk < BLOCK_SAMP) ? (n - blk) : BLOCK_SAMP;
      memset (mix, 0, cnt * sizeof (int32_t));
      for (unsigned k = 0; k < NVOICES; ++k)
        {
          uint32_t wbase = wave_base_va + v[k].wave_idx * WAVE_BYTES;
          uint32_t ph = v[k].phase;
          uint32_t step = v[k].step;
          int32_t gain = v[k].gain;
          uint32_t cur_page = 0xFFFFFFFFu;
          const uint8_t* page_ptr = NULL;

          for (uint32_t i = 0; i < cnt; ++i)
            {
              uint32_t byte_off = (ph >> 18) * 2u;
              uint32_t va = wbase + byte_off;
              uint32_t page = va & ~pmask;
              if (page != cur_page)
                {
                  if (page_ptr != NULL)
                    smmu_unpin (g, cur_page);
                  cur_page = page;
                  page_ptr = (const uint8_t*)smmu_pin (g, cur_page, 0);
                }
              int16_t s;
              memcpy (&s, page_ptr + (va & pmask), 2);
              mix[i] += ((int32_t)s * gain) >> 15;
              ph += step;
            }
          if (page_ptr != NULL)
            smmu_unpin (g, cur_page);
          v[k].phase = ph;
        }
      for (uint32_t i = 0; i < cnt; ++i)
        {
          int32_t acc = mix[i];
          if (acc > 32767)
            acc = 32767;
          else if (acc < -32768)
            acc = -32768;
          out[blk + i] = (int16_t)acc;
        }
    }
}

/* ---- Part B: Software watchpoint debugger ------------------------------- */

typedef struct ctrl_block
{
  uint32_t motor_pwm;
  uint32_t pid_kp;
  uint32_t pid_ki;
  uint32_t pid_kd;
  uint32_t current_limit_ma;
  uint32_t temp_limit_c;
  uint32_t fault_mask;
  uint32_t watchdog_ms;
} ctrl_block_t;

typedef struct watch_event
{
  uint32_t va;
  uint32_t pc;
  uint16_t insn;
  uint8_t reason;
} watch_event_t;

static watch_event_t s_watch_log[16];
static volatile uint32_t s_watch_n;

static void
watch_cb (const smmu_fault_info_t* info)
{
  if (s_watch_n < 16u)
    {
      s_watch_log[s_watch_n].va = info->va;
      s_watch_log[s_watch_n].pc = info->pc;
      s_watch_log[s_watch_n].insn = info->insn[0];
      s_watch_log[s_watch_n].reason = info->reason;
      s_watch_n++;
    }
}

/* Separate noinline culprits so each watchpoint hit has a distinct PC. */
static __attribute__ ((noinline)) void
culprit_pwm (volatile ctrl_block_t* c)
{
  c->motor_pwm = 9999u;
}
static __attribute__ ((noinline)) void
culprit_pid (volatile ctrl_block_t* c)
{
  c->pid_kp = 0xBAD1u;
  c->pid_kd = 0xBAD2u;
}
static __attribute__ ((noinline)) void
culprit_safety (volatile ctrl_block_t* c)
{
  c->current_limit_ma = 50000u;
  c->fault_mask = 0u;
}

void
app_synth_watch (const smmu_backend_t* flash_be, uint32_t pack_size)
{
  aprintf ("\n[App 3] 48 kHz Wavetable Synth & Software Watchpoints\n");
  smmu_space_t* g = smmu_global_space ();
  smmu_stats_t st;

  uint32_t pack_span = (pack_size + 0xFFFu) & ~0xFFFu;
  APP_CHECK_EQ (smmu_map (g, APP_WIN_PACK_RO, pack_span, SMMU_PROT_READ,
                          SMMU_MAP_COPY, NULL, flash_be, 0),
                SMMU_OK);

  const app_pack_header_t* hdr = (const app_pack_header_t*)APP_WIN_PACK_RO;
  const app_pack_entry_t* waves = find_entry (hdr, "waves.q15");
  APP_CHECK (waves != NULL);
  if (waves == NULL)
    return;
  uint32_t wave_va = APP_WIN_PACK_RO + waves->offset;

  /* Part A.1: Render 100 ms (4800 samples, 4 voices = 128 KB active out of
   * 512 KB flash bank) in Tier C (cold flash demand paging + emulation). */
  voice_t v[NVOICES];
  init_chord (v);
  smmu_reset_stats ();
  uint32_t t0 = app_cycles ();
  render_tier_c (wave_va, v, s_pcm_c, TOTAL_SAMP);
  uint32_t us_c = app_us_from_cycles (app_cycles () - t0);
  smmu_get_stats (&st);
  aprintf ("  1) synth Tier C (100 ms @ 48 kHz, cold+emul):   %lu.%lu ms "
           "(%lu.%lu%% RT, %lu faults, %lu page-ins)\n",
           (unsigned long)(us_c / 1000u), (unsigned long)((us_c % 1000u) / 100u),
           (unsigned long)(us_c / 1000u), (unsigned long)((us_c % 1000u) / 100u),
           (unsigned long)st.faults, (unsigned long)st.page_ins);

  /* Part A.2: Render the exact same 100 ms chord in Tier B (pinned, resident). */
  init_chord (v);
  smmu_reset_stats ();
  t0 = app_cycles ();
  render_tier_b (wave_va, v, s_pcm_b, TOTAL_SAMP);
  uint32_t us_b = app_us_from_cycles (app_cycles () - t0);
  smmu_get_stats (&st);
  aprintf ("  2) synth Tier B (100 ms @ 48 kHz, smmu_pin):    %lu.%lu ms "
           "(%lu.%lu%% RT, %lu faults, %lu page-ins)\n",
           (unsigned long)(us_b / 1000u), (unsigned long)((us_b % 1000u) / 100u),
           (unsigned long)(us_b / 1000u), (unsigned long)((us_b % 1000u) / 100u),
           (unsigned long)st.faults, (unsigned long)st.page_ins);

  /* Bit-exact match between Tier C and Tier B + non-zero signal RMS. */
  uint32_t diff = 0;
  uint64_t energy = 0;
  for (uint32_t i = 0; i < TOTAL_SAMP; ++i)
    {
      if (s_pcm_c[i] != s_pcm_b[i])
        diff++;
      int32_t s = s_pcm_b[i];
      energy += (uint64_t)(s * s);
    }
  APP_CHECK_EQ (diff, 0);
  APP_CHECK_EQ (st.faults, 0);
  APP_CHECK (energy > (uint64_t)TOTAL_SAMP * 1000000u);
  APP_CHECK (us_b < RENDER_MS * 1000u); /* must beat real time */

  /* Part A.3: Live patch switch to 4 different flash waveforms (waves 8..11):
   * clean flash pages are evicted with zero swap writes. */
  init_chord (v);
  for (unsigned k = 0; k < NVOICES; ++k)
    v[k].wave_idx = 8u + k;
  smmu_reset_stats ();
  t0 = app_cycles ();
  render_tier_b (wave_va, v, s_pcm_b, TOTAL_SAMP);
  uint32_t us_sw = app_us_from_cycles (app_cycles () - t0);
  smmu_get_stats (&st);
  APP_CHECK_EQ (st.swap_outs, 0);
  APP_CHECK (st.page_ins > 0);
  APP_CHECK (us_sw < RENDER_MS * 1000u);
  aprintf ("  3) synth patch switch (4 new flash waves):      %lu.%lu ms "
           "(%lu page-ins, %lu evictions, 0 swap writes)\n",
           (unsigned long)(us_sw / 1000u),
           (unsigned long)((us_sw % 1000u) / 100u),
           (unsigned long)st.page_ins, (unsigned long)st.evictions);

  APP_CHECK_EQ (smmu_unmap (g, APP_WIN_PACK_RO, pack_span), SMMU_OK);

  /* Part B: Software watchpoints (5 watched fields, > 4 hardware DWT limit). */
  uint32_t ps = smmu_page_size ();
  APP_CHECK_EQ (smmu_map (g, APP_WIN_SCRATCH, ps, SMMU_PROT_RW, SMMU_MAP_ANON,
                          NULL, NULL, 0),
                SMMU_OK);
  volatile ctrl_block_t* ctrl = (volatile ctrl_block_t*)APP_WIN_SCRATCH;
  ctrl->motor_pwm = 1200u;
  ctrl->pid_kp = 450u;
  ctrl->pid_ki = 25u;
  ctrl->pid_kd = 80u;
  ctrl->current_limit_ma = 2500u;
  ctrl->temp_limit_c = 85u;
  ctrl->fault_mask = 0xFFu;
  ctrl->watchdog_ms = 500u;

  /* Arm write watchpoint over the entire control struct page. */
  APP_CHECK_EQ (smmu_protect (g, APP_WIN_SCRATCH, ps, SMMU_PROT_READ),
                SMMU_OK);
  s_watch_n = 0;
  app_set_fault_capture (true, watch_cb);

  /* Reads work normally with zero watchpoint hits. */
  uint32_t sum = ctrl->motor_pwm + ctrl->pid_kp + ctrl->current_limit_ma
                 + ctrl->fault_mask;
  APP_CHECK_EQ (sum, 1200u + 450u + 2500u + 0xFFu);
  APP_CHECK_EQ (s_watch_n, 0);

  /* Trigger 5 stray writes from 3 different functions. */
  culprit_pwm (ctrl);
  culprit_pid (ctrl);
  culprit_safety (ctrl);
  app_set_fault_capture (false, NULL);

  /* Verify all 5 writes were logged with exact offsets and distinct PCs,
   * and original values are completely uncorrupted. */
  static const uint32_t want_off[5] = { 0u, 4u, 12u, 16u, 24u };
  APP_CHECK_EQ (s_watch_n, 5);
  for (uint32_t i = 0; i < 5u && i < s_watch_n; ++i)
    {
      APP_CHECK_EQ (s_watch_log[i].va, APP_WIN_SCRATCH + want_off[i]);
      APP_CHECK_EQ (s_watch_log[i].reason, SMMU_FAULT_PROT);
      APP_CHECK (s_watch_log[i].pc != 0);
    }
  APP_CHECK (s_watch_log[0].pc != s_watch_log[1].pc);
  APP_CHECK (s_watch_log[1].pc != s_watch_log[3].pc);
  APP_CHECK_EQ (ctrl->motor_pwm, 1200u);
  APP_CHECK_EQ (ctrl->pid_kp, 450u);
  APP_CHECK_EQ (ctrl->pid_kd, 80u);
  APP_CHECK_EQ (ctrl->current_limit_ma, 2500u);
  APP_CHECK_EQ (ctrl->fault_mask, 0xFFu);
  aprintf ("  4) software watchpoints: 5/5 stray writes trapped across "
           "3 functions (struct intact)\n");

  APP_CHECK_EQ (smmu_unmap (g, APP_WIN_SCRATCH, ps), SMMU_OK);
}
