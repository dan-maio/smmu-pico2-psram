/*
 * main.cpp - Dual-Core µOS++ IIIe SMP + libtlb_smmu.a Hardware Verification
 *            & Software TLB Benchmark Suite on Waveshare RP2350-PiZero.
 *
 * Exercises:
 *   Stage 1: 2-level demand L2 page tables (192 MB sparse tlb_mmap) +
 *            tlb_vmalloc() trailing guard-page overflow detection
 *   Stage 2: Software TLB benchmark on 16-page working set:
 *            TLB-bypass vs 1-entry cache vs 32-entry 2-way ASID Software TLB
 *   Stage 3: Dual-core µOS++ IIIe SMP per-thread private address spaces
 *            (distinct ASIDs at identical VA 0x60000000 + live SD swap pressure)
 *   Stage 4: Dual-core SMP shared memory, LDREX/STREX atomics, and live
 *            cross-core tlb_mprotect() TLB shootdown
 *   Stage 5: Persistent tlb_mmap(SHARED) + tlb_msync() + tlb_madvise(DONTNEED)
 *   Stage 6: Dual-core µOS++ IIIe SMP hardware-FPU float 300x300 linear solver
 *            using only libtlb_smmu.a (tlb_mmap + tlb_read/tlb_write + vfms.f32)
 */

#include <cmsis-plus/rtos/os.h>

#include <bsp/multicore.hpp>
#include <bsp/rp2350.hpp>

#include <tlb_smmu/uos_smp.h>

extern "C"
{
  void     port_smp_secondary_start (void);
  uint32_t port_core1_stack_top (void);
  void     port_smp_core0_ipi_enable (void);
  uint32_t port_cpu_id (void);
}

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace os::rtos;

#ifndef FRAMES_KB
#define FRAMES_KB 128u
#endif

extern "C"
{
  void     aprintf (const char* fmt, ...);
  void     app_exit (int code);
  uint32_t app_cycles (void);
  uint32_t app_cpu_hz (void);
}

/* -------------------------------------------------------------------------
 * Globals: SRAM frame pool (128 KB = 32 x 4 KB), check counters, barriers
 * ------------------------------------------------------------------------- */

static uint8_t s_frames[FRAMES_KB << 10] __attribute__ ((aligned (4096)));
static uint8_t s_worker_stacks[2][4096] __attribute__ ((aligned (8)));
static int     s_pass = 0;
static int     s_fail = 0;

static void
fmt_sci (char* out, size_t n, double v)
{
  if (v == 0.0)
    {
      std::snprintf (out, n, "0.000e+00");
      return;
    }
  int neg = (v < 0.0);
  if (neg)
    v = -v;
  int exp = 0;
  while (v >= 10.0) { v *= 0.1; exp++; }
  while (v < 1.0)   { v *= 10.0; exp--; }
  int scaled = static_cast<int> (v * 1000.0 + 0.5);
  if (scaled >= 10000) { scaled /= 10; exp++; }
  std::snprintf (out, n, "%s%d.%03de%+03d", neg ? "-" : "", scaled / 1000,
                 scaled % 1000, exp);
}

static void
check (bool cond, const char* msg)
{
  if (cond)
    {
      s_pass++;
    }
  else
    {
      s_fail++;
      aprintf ("  [FAIL] %s\n", msg);
    }
}

/* Dual-core hardware barrier using RP2350 SIO spinlock 2. */
struct smp_barrier_t
{
  volatile uint32_t count;
  volatile uint32_t phase;
};

static smp_barrier_t s_bar = { 0u, 0u };

static void
smp_barrier_wait (void)
{
  constexpr uint32_t kSpin2 = 0xD0000100u + 2u * 4u;
  uint32_t           my_phase;
  __asm__ volatile ("dmb" ::: "memory");
  while (rp2350::reg (kSpin2) == 0u)
    {
    }
  my_phase = s_bar.phase;
  uint32_t c = s_bar.count + 1u;
  s_bar.count = c;
  if (c == 2u)
    {
      s_bar.count = 0u;
      __asm__ volatile ("dmb" ::: "memory");
      s_bar.phase = my_phase + 1u;
    }
  __asm__ volatile ("dmb" ::: "memory");
  rp2350::reg (kSpin2) = 1u;
  while (s_bar.phase == my_phase)
    {
      if (rp2350::cpu_id () == 0u)
        tlb_uos_flush_core1_fault ();
      __asm__ volatile ("" ::: "memory");
    }
  __asm__ volatile ("dmb" ::: "memory");
}

/* SEGV hook for guard-page and mprotect shootdown verification. */
struct segv_capture_t
{
  volatile uint32_t count;
  volatile uint32_t last_va;
  volatile uint8_t  last_reason;
  volatile uint8_t  last_cpu;
  volatile uint16_t last_asid;
};

static segv_capture_t s_segv = { 0u, 0u, 0u, 0u, 0u };

static int
segv_skip_hook (const tlb_fault_info_t* info, void* ctx)
{
  segv_capture_t* c = static_cast<segv_capture_t*> (ctx);
  c->last_va        = info->va;
  c->last_reason    = info->reason;
  c->last_cpu       = info->cpu;
  c->last_asid      = info->asid;
  c->count          = c->count + 1u;
  return 1; /* skip faulting instruction cleanly */
}

/* -------------------------------------------------------------------------
 * Stage 1: 2-level demand L2 page tables (192 MB sparse) + vmalloc guard
 * ------------------------------------------------------------------------- */

static void
run_stage1_sparse_and_vmalloc (void)
{
  aprintf ("\n[Stage 1] 2-Level Demand Page Tables (192 MB Sparse) & vmalloc Guard\n");
  tlb_stats_t st0, st1;
  tlb_stats_get (&st0);

  uint32_t t0 = app_cycles ();
  void*    p1 = tlb_mmap (nullptr, 64u << 20, TLB_PROT_RW,
                          TLB_MAP_ANON | TLB_MAP_GLOBAL, nullptr, 0u);
  void*    p2 = tlb_mmap (nullptr, 128u << 20, TLB_PROT_RW,
                          TLB_MAP_ANON | TLB_MAP_GLOBAL, nullptr, 0u);
  uint32_t map_cyc = app_cycles () - t0;

  check (p1 != TLB_MAP_FAILED && p2 != TLB_MAP_FAILED,
         "mmap 64 MB + 128 MB = 192 MB sparse");

  tlb_stats_get (&st1);
  check (st1.l2_in_use == 0u, "0 L2 tables allocated before first touch");
  check (st1.free_frames == (FRAMES_KB >> 2), "0 SRAM frames used before touch");

  /* Touch first & last 4 KB page of both huge arrays (4 pages across 192 MB). */
  volatile uint32_t* a1 = static_cast<volatile uint32_t*> (p1);
  volatile uint32_t* a2 = static_cast<volatile uint32_t*> (p2);
  a1[0]                 = 0x11110001u;
  a1[(64u << 18) - 1u]  = 0x1111FFFFu;
  a2[0]                 = 0x22220001u;
  a2[(128u << 18) - 1u] = 0x2222FFFFu;

  check (a1[0] == 0x11110001u && a1[(64u << 18) - 1u] == 0x1111FFFFu,
         "64 MB array endpoints readback");
  check (a2[0] == 0x22220001u && a2[(128u << 18) - 1u] == 0x2222FFFFu,
         "128 MB array endpoints readback");

  tlb_stats_get (&st1);
  aprintf ("  192 MB mmap in %lu cyc: only %lu L2 tables (%lu KB) & %lu SRAM frames used!\n",
           (unsigned long)map_cyc, (unsigned long)st1.l2_in_use,
           (unsigned long)(st1.l2_in_use * 2u),
           (unsigned long)((FRAMES_KB >> 2) - st1.free_frames));
  check (st1.l2_in_use >= 3u && st1.l2_in_use <= 4u,
         "only 3-4 L2 tables materialized across 192 MB");
  check (st1.free_frames == (FRAMES_KB >> 2) - 4u, "only 4 SRAM frames used");

  check (tlb_munmap (p1, 64u << 20) == TLB_OK, "munmap 64 MB");
  check (tlb_munmap (p2, 128u << 20) == TLB_OK, "munmap 128 MB");
  tlb_stats_get (&st1);
  check (st1.l2_in_use == 0u && st1.free_frames == (FRAMES_KB >> 2),
         "all L2 tables & SRAM frames reclaimed after munmap");

  /* vmalloc + trailing 4 KB guard page overflow trap. */
  uint32_t* vbuf = static_cast<uint32_t*> (tlb_vmalloc_global (8192u));
  check (vbuf != nullptr, "tlb_vmalloc_global(8192)");
  volatile uint32_t* vp = vbuf;
  vp[0]    = 0xCAFE0001u;
  vp[2047] = 0xCAFE0002u;
  check (vp[0] == 0xCAFE0001u && vp[2047] == 0xCAFE0002u, "vmalloc valid R/W");

  s_segv.count = 0u;
  tlb_set_segv_hook (segv_skip_hook, &s_segv);
  vp[2048] = 0xDEADBAD0u; /* 1 word past 8 KB -> automatic guard page! */
  tlb_set_segv_hook (nullptr, nullptr);
  check (s_segv.count == 1u && s_segv.last_reason == TLB_FAULT_UNMAPPED,
         "vmalloc trailing guard page caught overflow");
  aprintf ("  vmalloc(8 KB) overflow at 0x%08lx caught (reason=%u, ok)\n",
           (unsigned long)s_segv.last_va, (unsigned)s_segv.last_reason);

  tlb_vfree (vbuf);
  tlb_stats_get (&st1);
  check (st1.l2_in_use == 0u && st1.free_frames == (FRAMES_KB >> 2),
         "tlb_vfree reclaimed all resources");
}

/* -------------------------------------------------------------------------
 * Stage 2: Software TLB Benchmark (Bypass vs 1-entry vs 32-entry 2-way)
 * ------------------------------------------------------------------------- */

static uint32_t
bench_16page_stride (volatile uint32_t* base, uint32_t passes,
                     uint32_t* out_hits, uint32_t* out_misses)
{
  constexpr uint32_t kPages = 16u;
  constexpr uint32_t kStep  = 1024u; /* 4 KB = 1024 uint32_t */

  /* Warm up frames first (already resident), flush TLB, reset stats. */
  tlb_flush_all ();
  tlb_stats_reset ();

  uint32_t sum = 0u;
  uint32_t t0  = app_cycles ();
  for (uint32_t p = 0u; p < passes; ++p)
    {
      for (uint32_t i = 0u; i < kPages; ++i)
        sum += base[i * kStep + (p & 63u)];
    }
  uint32_t cyc = app_cycles () - t0;
  (void)sum;

  tlb_stats_t st;
  tlb_stats_get (&st);
  *out_hits   = st.tlb_hits;
  *out_misses = st.tlb_misses;
  return cyc;
}

static void
run_stage2_tlb_benchmark (void)
{
  aprintf ("\n[Stage 2] Software TLB Benchmark (16-Page Working Set, 16,000 Reads)\n");

  void* buf = tlb_mmap (nullptr, 16u * 4096u, TLB_PROT_RW,
                        TLB_MAP_ANON | TLB_MAP_GLOBAL, nullptr, 0u);
  check (buf != TLB_MAP_FAILED, "mmap 64 KB benchmark buffer");

  volatile uint32_t* vp = static_cast<volatile uint32_t*> (buf);
  for (uint32_t i = 0u; i < 16u; ++i)
    vp[i * 1024u] = 0x100u + i;

  constexpr uint32_t kPasses = 1000u; /* 16,000 reads total */
  constexpr uint32_t kOps    = kPasses * 16u;
  uint32_t           mhz     = app_cpu_hz () / 1000000u;

  uint32_t h0, m0, h1, m1, h32, m32;

  tlb_set_mode (0u, 0u); /* TLB disabled: walks 2-level PSRAM L2 every time */
  uint32_t c_bypass = bench_16page_stride (vp, kPasses, &h0, &m0);

  tlb_set_mode (1u, 1u); /* 1-entry cache (like original smmu) */
  uint32_t c_1ent = bench_16page_stride (vp, kPasses, &h1, &m1);

  tlb_set_mode (TLB_SETS, TLB_WAYS); /* 32-entry 2-way ASID Software TLB */
  uint32_t c_32ent = bench_16page_stride (vp, kPasses, &h32, &m32);

  aprintf ("  TLB Bypass (L2 walk) : %4lu cyc/op (%lu.%02lu us) | hits %5lu miss %5lu\n",
           (unsigned long)(c_bypass / kOps),
           (unsigned long)((c_bypass / kOps) / mhz),
           (unsigned long)(((c_bypass / kOps) * 100u / mhz) % 100u),
           (unsigned long)h0, (unsigned long)m0);
  aprintf ("  1-Entry Cache (smmu) : %4lu cyc/op (%lu.%02lu us) | hits %5lu miss %5lu\n",
           (unsigned long)(c_1ent / kOps),
           (unsigned long)((c_1ent / kOps) / mhz),
           (unsigned long)(((c_1ent / kOps) * 100u / mhz) % 100u),
           (unsigned long)h1, (unsigned long)m1);
  uint32_t spx100 = (c_32ent > 0u) ? ((c_1ent * 100u) / c_32ent) : 0u;
  aprintf ("  32-Entry 2-Way TLB   : %4lu cyc/op (%lu.%02lu us) | hits %5lu miss %5lu (%lu.%02lux faster!)\n",
           (unsigned long)(c_32ent / kOps),
           (unsigned long)((c_32ent / kOps) / mhz),
           (unsigned long)(((c_32ent / kOps) * 100u / mhz) % 100u),
           (unsigned long)h32, (unsigned long)m32,
           (unsigned long)(spx100 / 100u), (unsigned long)(spx100 % 100u));

  check (h1 == 0u && m1 == kOps, "1-entry cache misses 100% on 16-page stride");
  check (h32 == kOps - 16u && m32 == 16u,
         "32-entry 2-way Soft-TLB achieves 99.9% hit rate (16 cold misses)");
  check (c_32ent < c_1ent, "32-entry Soft-TLB faster than 1-entry cache");

  tlb_munmap (buf, 16u * 4096u);
}

/* -------------------------------------------------------------------------
 * Stages 3 & 4: Dual-Core µOS++ IIIe SMP Per-Thread Spaces, Atomics, Shootdown
 * ------------------------------------------------------------------------- */

static tlb_space_t        s_space_a, s_space_b;
static volatile bool      s_threads_ready = false;
static volatile uint32_t* s_shared_page   = nullptr;
static volatile int       s_worker_err[2] = { 0, 0 };
static volatile uint32_t  s_c1_shoot_ok   = 0u;

/* Emulated LDREX/STREX atomic increment inside the virtual window! */
static void
virtual_atomic_inc (volatile uint32_t* ptr)
{
  uint32_t val, status;
  do
    {
      __asm__ volatile ("ldrex %0, [%2]\n\t"
                        "adds  %0, %0, #1\n\t"
                        "strex %1, %0, [%2]"
                        : "=&r"(val), "=&r"(status)
                        : "r"(ptr)
                        : "cc", "memory");
    }
  while (status != 0u);
}

static volatile uint32_t s_worker_done[2] = { 0u, 0u };

static void*
smp_worker_func (void* arg)
{
  unsigned cid = static_cast<unsigned> (reinterpret_cast<uintptr_t> (arg));

  /* Wait until main has pinned affinity and bound our private tlb_space_t. */
  while (!s_threads_ready || port_cpu_id () != cid)
    this_thread::yield ();

  if (cid == 1u)
    tlb_uos_smp_core1_init ();

  smp_barrier_wait ();

  /* --- Stage 3: Both cores use the EXACT SAME virtual address 0x60000000
   *     in their own µOS++ thread-bound private address spaces (ASID 1 vs 2)!
   *     24 pages/core = 48 pages (192 KB) > 128 KB SRAM -> live SD swap! --- */
  void* p = tlb_mmap (reinterpret_cast<void*> (0x60000000u), 16u << 20,
                      TLB_PROT_RW, TLB_MAP_ANON | TLB_MAP_FIXED, nullptr, 0u);
  if (p != reinterpret_cast<void*> (0x60000000u))
    s_worker_err[cid] |= 1;

  volatile uint32_t* arr = static_cast<volatile uint32_t*> (p);
  uint32_t           sig = (cid == 0u) ? 0xA0000000u : 0xB0000000u;

  /* Stride across the 16 MB virtual array (24 pages spaced 512 KB apart). */
  constexpr uint32_t kTestPages = 24u;
  constexpr uint32_t kStrideW   = (512u << 10) / 4u; /* 512 KB stride */
  for (uint32_t i = 0u; i < kTestPages; ++i)
    {
      arr[i * kStrideW]       = sig | i;
      arr[i * kStrideW + 511] = ~(sig | i);
    }

  smp_barrier_wait ();

  /* Read back after forced dual-core SD swap eviction & verify 100% isolation. */
  for (uint32_t i = 0u; i < kTestPages; ++i)
    {
      uint32_t v0 = arr[i * kStrideW];
      uint32_t v1 = arr[i * kStrideW + 511];
      if (v0 != (sig | i) || v1 != ~(sig | i))
        s_worker_err[cid] |= 2;
    }

  smp_barrier_wait ();

  if (tlb_munmap (p, 16u << 20) != TLB_OK)
    s_worker_err[cid] |= 4;

  smp_barrier_wait ();

  /* --- Stage 4A: Concurrent dual-core LDREX/STREX atomics on shared VA --- */
  constexpr uint32_t kAtomicIters = 1000u;
  for (uint32_t i = 0u; i < kAtomicIters; ++i)
    virtual_atomic_inc (&s_shared_page[0]);

  smp_barrier_wait ();

  /* --- Stage 4B: Live cross-core mprotect() -> TLB shootdown test! --- */
  if (cid == 1u)
    {
      s_shared_page[4] = 0x12345678u; /* fills Core 1 TLB with RW entry */
    }
  smp_barrier_wait ();

  if (cid == 0u)
    {
      s_segv.count = 0u;
      tlb_set_segv_hook (segv_skip_hook, &s_segv);
      tlb_mprotect (const_cast<uint32_t*> (s_shared_page), 4096u,
                    TLB_PROT_READ);
    }
  smp_barrier_wait ();

  if (cid == 1u)
    {
      uint32_t before  = s_segv.count;
      s_shared_page[4] = 0xBAD00000u; /* MUST trap on Core 1 despite warm TLB! */
      if (s_segv.count == before + 1u && s_segv.last_reason == TLB_FAULT_PROTECT
          && s_segv.last_cpu == 1u && s_shared_page[4] == 0x12345678u)
        s_c1_shoot_ok = 1u;
    }
  smp_barrier_wait ();

  if (cid == 0u)
    tlb_set_segv_hook (nullptr, nullptr);

  __asm__ volatile ("dmb" ::: "memory");
  s_worker_done[cid] = 1u;
  return nullptr;
}

static void
run_stage3_and_4_smp (void)
{
  aprintf ("\n[Stage 3 & 4] Dual-Core µOS++ IIIe SMP Per-Thread Spaces, Atomics & TLB Shootdown\n");

  check (tlb_space_init (&s_space_a, "proc-A") == TLB_OK, "create space_A");
  check (tlb_space_init (&s_space_b, "proc-B") == TLB_OK, "create space_B");
  aprintf ("  created private spaces: '%s' (ASID=%u), '%s' (ASID=%u)\n",
           s_space_a.name, (unsigned)s_space_a.asid, s_space_b.name,
           (unsigned)s_space_b.asid);

  void* sh = tlb_mmap (nullptr, 4096u, TLB_PROT_RW,
                       TLB_MAP_ANON | TLB_MAP_GLOBAL, nullptr, 0u);
  check (sh != TLB_MAP_FAILED, "mmap global shared page");
  s_shared_page    = static_cast<volatile uint32_t*> (sh);
  s_shared_page[0] = 0u;

  tlb_stats_t st0, st1;
  tlb_stats_get (&st0);

  s_threads_ready = false;
  s_worker_err[0] = 0;
  s_worker_err[1] = 0;
  s_c1_shoot_ok   = 0u;

  thread::attributes attr0 = thread::initializer;
  attr0.th_stack_address    = s_worker_stacks[0];
  attr0.th_stack_size_bytes = sizeof (s_worker_stacks[0]);
  thread::attributes attr1 = thread::initializer;
  attr1.th_stack_address    = s_worker_stacks[1];
  attr1.th_stack_size_bytes = sizeof (s_worker_stacks[1]);
  thread* th0 = new thread ("proc_A", smp_worker_func,
                            reinterpret_cast<void*> (static_cast<uintptr_t> (0u)),
                            attr0);
  thread* th1 = new thread ("proc_B", smp_worker_func,
                            reinterpret_cast<void*> (static_cast<uintptr_t> (1u)),
                            attr1);

  /* Bind each µOS++ thread to its own private ASID address space! */
  check (tlb_uos_bind_thread (th0, &s_space_a) == TLB_OK, "bind proc_A -> space_A");
  check (tlb_uos_bind_thread (th1, &s_space_b) == TLB_OK, "bind proc_B -> space_B");

  s_worker_done[0] = 0u;
  s_worker_done[1] = 0u;
  th0->cpu_affinity (1u << 0);
  th1->cpu_affinity (1u << 1);
  __asm__ volatile ("dmb" ::: "memory");
  s_threads_ready = true;

  while (!s_worker_done[0] || !s_worker_done[1])
    {
      tlb_uos_flush_core1_fault ();
      sysclock.sleep_for (20);
    }
  sysclock.sleep_for (20);
  tlb_uos_flush_core1_fault ();

  tlb_uos_unbind_thread (th0);
  tlb_uos_unbind_thread (th1);
  delete th0;
  delete th1;

  tlb_stats_get (&st1);

  check (s_worker_err[0] == 0 && s_worker_err[1] == 0,
         "dual-core private 16 MB spaces at 0x60000000 isolated across SD swap");
  check (s_shared_page[0] == 2000u,
         "dual-core LDREX/STREX atomics exact (1000 + 1000 == 2000)");
  check (s_c1_shoot_ok == 1u,
         "Core 0 mprotect(RO) shot down Core 1 hot TLB entry immediately");
  check (st1.swap_outs > st0.swap_outs && st1.swap_ins > st0.swap_ins,
         "real microSD swap-out & swap-in exercised under dual-core SMP");

  aprintf ("  private 2x16 MB @ 0x60000000: err=(%d,%d), SD swap out=%lu in=%lu\n",
           s_worker_err[0], s_worker_err[1],
           (unsigned long)(st1.swap_outs - st0.swap_outs),
           (unsigned long)(st1.swap_ins - st0.swap_ins));
  aprintf ("  SMP atomics: %lu/2000 | Cross-core mprotect TLB shootdown: %s (shootdowns=%lu)\n",
           (unsigned long)s_shared_page[0], s_c1_shoot_ok ? "PASS" : "FAIL",
           (unsigned long)(st1.tlb_shootdowns - st0.tlb_shootdowns));

  tlb_munmap (sh, 4096u);
  tlb_space_destroy (&s_space_a);
  tlb_space_destroy (&s_space_b);
}

/* -------------------------------------------------------------------------
 * Stage 5: Persistent tlb_mmap(SHARED) + tlb_msync() + tlb_madvise(DONTNEED)
 * ------------------------------------------------------------------------- */

static void
run_stage5_persistent_and_madvise (const tlb_sd_info_t& sd)
{
  aprintf ("\n[Stage 5] Persistent tlb_mmap(SHARED) + tlb_msync() + tlb_madvise()\n");

  constexpr uint32_t kPersistBytes = 256u << 10; /* 256 KB = 64 pages > 32 frames */
  uint32_t           persist_lba
      = sd.swap_lba + ((sd.swap_bytes - kPersistBytes) >> 9);

  tlb_backend_t   pbe;
  tlb_sd_be_ctx_t pctx;
  check (tlb_backend_sdcard_init (&pbe, &pctx, persist_lba, kPersistBytes, 0u)
             == TLB_OK,
         "init persistent SD backend");

  void* m = tlb_mmap (nullptr, kPersistBytes, TLB_PROT_RW,
                      TLB_MAP_SHARED | TLB_MAP_GLOBAL, &pbe, 0u);
  check (m != TLB_MAP_FAILED, "mmap 256 KB persistent SD region");

  volatile uint32_t* vp = static_cast<volatile uint32_t*> (m);
  constexpr uint32_t kPages = 40u; /* > 32 SRAM frames -> forces SD flush! */
  for (uint32_t p = 0u; p < kPages; ++p)
    {
      vp[p * 1024u]       = 0x544C4200u | p;
      vp[p * 1024u + 100] = 0xBEEF0000u ^ (p * 37u);
    }

  check (tlb_msync (m, kPersistBytes) == TLB_OK, "tlb_msync() flush dirty pages");
  check (tlb_munmap (m, kPersistBytes) == TLB_OK, "munmap persistent region");

  /* Remap cold from microSD and verify every written page persisted bit-exact! */
  void* m2 = tlb_mmap (nullptr, kPersistBytes, TLB_PROT_READ,
                       TLB_MAP_SHARED | TLB_MAP_GLOBAL, &pbe, 0u);
  check (m2 != TLB_MAP_FAILED, "cold remap persistent SD region RO");
  volatile uint32_t* vp2 = static_cast<volatile uint32_t*> (m2);
  uint32_t           bad = 0u;
  for (uint32_t p = 0u; p < kPages; ++p)
    {
      if (vp2[p * 1024u] != (0x544C4200u | p)
          || vp2[p * 1024u + 100] != (0xBEEF0000u ^ (p * 37u)))
        bad++;
    }
  check (bad == 0u, "40 persistent pages verified cold from microSD");

  /* madvise(DONTNEED) drops all resident frames immediately. */
  check (tlb_madvise (m2, kPersistBytes, TLB_MADV_DONTNEED) == TLB_OK,
         "tlb_madvise(DONTNEED)");
  tlb_stats_t st;
  tlb_stats_get (&st);
  check (st.free_frames == (FRAMES_KB >> 2),
         "DONTNEED released all SRAM frames");
  aprintf ("  256 KB persistent msync/cold-read: %lu bad | DONTNEED free frames: %lu/%lu\n",
           (unsigned long)bad, (unsigned long)st.free_frames,
           (unsigned long)(FRAMES_KB >> 2));

  tlb_munmap (m2, kPersistBytes);
}

/* -------------------------------------------------------------------------
 * Stage 6: Dual-Core µOS++ IIIe SMP hw-FPU float 300x300 Mini-Solver
 *          written cleanly against libtlb_smmu.a (tlb_mmap + tlb_read/write)
 * ------------------------------------------------------------------------- */

namespace mini_mat
{
  constexpr uint32_t kN     = 300u;
  constexpr uint32_t kB     = 50u;
  constexpr uint32_t kNB    = kN / kB; /* 6 */
  constexpr uint32_t kBlkSz = kB * kB * sizeof (float);       /* 10,000 B */
  constexpr uint32_t kStrd  = 3u * 4096u;                     /* 12,288 B = 3 pages */
  constexpr uint32_t kMatSz = kNB * kNB * kStrd;              /* 432 KB > 128 KB SRAM */

  uint32_t s_mat_va = 0u;
  float    s_x_true[kN], s_b[kN], s_b_orig[kN], s_x[kN];
  float    s_piv_lu[kB][kB];
  int      s_piv_ipiv[kB];
  float    s_Akj[kB][kB];
  float    s_M[2][kB][kB];
  float    s_Aij[2][kB][kB];
  uint32_t s_mm_cnt[2] = { 0u, 0u };

  inline float
  offdiag (uint32_t r, uint32_t c)
  {
    uint32_t h = r * 2654435761u ^ c * 2246822519u ^ 0x9E3779B9u;
    h ^= h >> 16;
    h *= 0x85EBCA6Bu;
    h ^= h >> 13;
    return -5.0f + (10.0f / 65535.0f) * static_cast<float> (h & 0xFFFFu);
  }

  inline uint32_t blk_va (uint32_t br, uint32_t bc)
  {
    return s_mat_va + (br * kNB + bc) * kStrd;
  }

  __attribute__ ((section (".sram_text"), noinline)) void
  mat_mul_sub (float C[kB][kB], const float M[kB][kB], const float B[kB][kB])
  {
    for (uint32_t i = 0u; i < kB; ++i)
      for (uint32_t k = 0u; k < kB; ++k)
        {
          float mik = M[i][k];
          for (uint32_t j = 0u; j < kB; ++j)
            C[i][j] -= mik * B[k][j];
        }
  }

  void
  lu_factor_T (const float A[kB][kB])
  {
    for (uint32_t i = 0u; i < kB; ++i)
      for (uint32_t j = 0u; j < kB; ++j)
        s_piv_lu[i][j] = A[j][i];
    for (uint32_t k = 0u; k < kB; ++k)
      {
        uint32_t p = k;
        float    m = std::fabs (s_piv_lu[k][k]);
        for (uint32_t i = k + 1u; i < kB; ++i)
          {
            float v = std::fabs (s_piv_lu[i][k]);
            if (v > m) { m = v; p = i; }
          }
        s_piv_ipiv[k] = static_cast<int> (p);
        if (p != k)
          for (uint32_t j = 0u; j < kB; ++j)
            {
              float t = s_piv_lu[k][j];
              s_piv_lu[k][j] = s_piv_lu[p][j];
              s_piv_lu[p][j] = t;
            }
        float inv = 1.0f / s_piv_lu[k][k];
        for (uint32_t i = k + 1u; i < kB; ++i)
          {
            float f = s_piv_lu[i][k] * inv;
            s_piv_lu[i][k] = f;
            for (uint32_t j = k + 1u; j < kB; ++j)
              s_piv_lu[i][j] -= f * s_piv_lu[k][j];
          }
      }
  }

  void
  solve_rows_T (const float R[kB][kB], float X[kB][kB])
  {
    float y[kB];
    for (uint32_t r = 0u; r < kB; ++r)
      {
        for (uint32_t i = 0u; i < kB; ++i) y[i] = R[r][i];
        for (uint32_t k = 0u; k < kB; ++k)
          {
            uint32_t p = static_cast<uint32_t> (s_piv_ipiv[k]);
            if (p != k) { float t = y[k]; y[k] = y[p]; y[p] = t; }
          }
        for (uint32_t i = 1u; i < kB; ++i)
          {
            float s = y[i];
            for (uint32_t j = 0u; j < i; ++j) s -= s_piv_lu[i][j] * y[j];
            y[i] = s;
          }
        for (int i = static_cast<int> (kB) - 1; i >= 0; --i)
          {
            float s = y[i];
            for (uint32_t j = i + 1u; j < kB; ++j) s -= s_piv_lu[i][j] * y[j];
            y[i] = s / s_piv_lu[i][i];
          }
        for (uint32_t i = 0u; i < kB; ++i) X[r][i] = y[i];
      }
  }

  void
  lu_solve_vec (const float A[kB][kB], const float rhs[kB], float out[kB])
  {
    static float lu[kB][kB];
    std::memcpy (lu, A, sizeof (lu));
    for (uint32_t i = 0u; i < kB; ++i) out[i] = rhs[i];
    for (uint32_t k = 0u; k < kB; ++k)
      {
        uint32_t p = k;
        float    m = std::fabs (lu[k][k]);
        for (uint32_t i = k + 1u; i < kB; ++i)
          { float v = std::fabs (lu[i][k]); if (v > m) { m = v; p = i; } }
        if (p != k)
          {
            for (uint32_t j = 0u; j < kB; ++j)
              { float t = lu[k][j]; lu[k][j] = lu[p][j]; lu[p][j] = t; }
            float t = out[k]; out[k] = out[p]; out[p] = t;
          }
        float inv = 1.0f / lu[k][k];
        for (uint32_t i = k + 1u; i < kB; ++i)
          {
            float f = lu[i][k] * inv;
            lu[i][k] = f;
            for (uint32_t j = k + 1u; j < kB; ++j) lu[i][j] -= f * lu[k][j];
            out[i] -= f * out[k];
          }
      }
    for (int i = static_cast<int> (kB) - 1; i >= 0; --i)
      {
        float s = out[i];
        for (uint32_t j = i + 1u; j < kB; ++j) s -= lu[i][j] * out[j];
        out[i] = s / lu[i][i];
      }
  }

  void*
  solver_worker (void* arg)
  {
    unsigned cid = static_cast<unsigned> (reinterpret_cast<uintptr_t> (arg));
    while (!s_threads_ready || port_cpu_id () != cid)
      this_thread::yield ();
    if (cid == 1u)
      tlb_uos_smp_core1_init ();
    smp_barrier_wait ();

    for (uint32_t k = 0u; k < kNB - 1u; ++k)
      {
        if (cid == 0u)
          {
            tlb_read (nullptr, blk_va (k, k), s_Aij[0], kBlkSz);
            lu_factor_T (s_Aij[0]);
          }
        smp_barrier_wait ();

        for (uint32_t i0 = k + 1u; i0 < kNB; i0 += 2u)
          {
            uint32_t my_i = i0 + cid;
            bool     has  = (my_i < kNB);
            if (has)
              {
                tlb_read (nullptr, blk_va (my_i, k), s_Aij[cid], kBlkSz);
                solve_rows_T (s_Aij[cid], s_M[cid]);
                float*       bi = &s_b[my_i * kB];
                const float* bk = &s_b[k * kB];
                for (uint32_t r = 0u; r < kB; ++r)
                  {
                    float s = 0.0f;
                    for (uint32_t c = 0u; c < kB; ++c) s += s_M[cid][r][c] * bk[c];
                    bi[r] -= s;
                  }
              }
            for (uint32_t j = k + 1u; j < kNB; ++j)
              {
                if (cid == 0u)
                  tlb_read (nullptr, blk_va (k, j), s_Akj, kBlkSz);
                smp_barrier_wait ();
                if (has)
                  {
                    tlb_read (nullptr, blk_va (my_i, j), s_Aij[cid], kBlkSz);
                    mat_mul_sub (s_Aij[cid], s_M[cid], s_Akj);
                    tlb_write (nullptr, blk_va (my_i, j), s_Aij[cid], kBlkSz);
                    s_mm_cnt[cid]++;
                  }
                smp_barrier_wait ();
              }
          }
      }
    __asm__ volatile ("dmb" ::: "memory");
    s_worker_done[cid] = 1u;
    return nullptr;
  }
} // namespace mini_mat

static void
run_stage6_mini_solver (void)
{
  aprintf ("\n[Stage 6] Dual-Core µOS++ SMP hw-FPU float 300x300 Solver via libtlb_smmu.a\n");
  using namespace mini_mat;

  void* mat = tlb_mmap (nullptr, kMatSz, TLB_PROT_RW,
                        TLB_MAP_ANON | TLB_MAP_GLOBAL, nullptr, 0u);
  check (mat != TLB_MAP_FAILED, "mmap 432 KB float matrix");
  s_mat_va = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (mat));

  for (uint32_t i = 0u; i < kN; ++i)
    {
      s_x_true[i] = 1.0f + 0.01f * static_cast<float> (static_cast<int> (i % 200u) - 100);
      s_b[i]      = 0.0f;
    }

  for (uint32_t br = 0u; br < kNB; ++br)
    {
      float row_sum[kB] = { 0.0f };
      for (uint32_t bc = 0u; bc < kNB; ++bc)
        {
          if (bc == br) continue;
          for (uint32_t r = 0u; r < kB; ++r)
            for (uint32_t c = 0u; c < kB; ++c)
              {
                float v = offdiag (br * kB + r, bc * kB + c);
                s_Aij[0][r][c] = v;
                row_sum[r] += std::fabs (v);
                s_b[br * kB + r] += v * s_x_true[bc * kB + c];
              }
          tlb_write (nullptr, blk_va (br, bc), s_Aij[0], kBlkSz);
        }
      for (uint32_t r = 0u; r < kB; ++r)
        for (uint32_t c = 0u; c < kB; ++c)
          {
            float v = (r == c) ? (row_sum[r] + 5.0f)
                               : offdiag (br * kB + r, br * kB + c);
            s_Aij[0][r][c] = v;
            s_b[br * kB + r] += v * s_x_true[br * kB + c];
          }
      tlb_write (nullptr, blk_va (br, br), s_Aij[0], kBlkSz);
    }
  std::memcpy (s_b_orig, s_b, sizeof (s_b));

  s_mm_cnt[0]     = 0u;
  s_mm_cnt[1]     = 0u;
  s_threads_ready = false;

  uint32_t           t0    = app_cycles ();
  thread::attributes attr0 = thread::initializer;
  attr0.th_stack_address    = s_worker_stacks[0];
  attr0.th_stack_size_bytes = sizeof (s_worker_stacks[0]);
  thread::attributes attr1 = thread::initializer;
  attr1.th_stack_address    = s_worker_stacks[1];
  attr1.th_stack_size_bytes = sizeof (s_worker_stacks[1]);
  thread* th0 = new thread ("mat0", solver_worker,
                            reinterpret_cast<void*> (static_cast<uintptr_t> (0u)),
                            attr0);
  thread* th1 = new thread ("mat1", solver_worker,
                            reinterpret_cast<void*> (static_cast<uintptr_t> (1u)),
                            attr1);
  s_worker_done[0] = 0u;
  s_worker_done[1] = 0u;
  th0->cpu_affinity (1u << 0);
  th1->cpu_affinity (1u << 1);
  __asm__ volatile ("dmb" ::: "memory");
  s_threads_ready = true;
  while (!s_worker_done[0] || !s_worker_done[1])
    {
      tlb_uos_flush_core1_fault ();
      sysclock.sleep_for (20);
    }
  sysclock.sleep_for (20);
  tlb_uos_flush_core1_fault ();
  delete th0;
  delete th1;

  /* Back-substitution on Core 0. */
  for (int bi = static_cast<int> (kNB) - 1; bi >= 0; --bi)
    {
      float rhs[kB];
      for (uint32_t r = 0u; r < kB; ++r) rhs[r] = s_b[bi * kB + r];
      for (uint32_t bj = bi + 1u; bj < kNB; ++bj)
        {
          tlb_read (nullptr, blk_va (bi, bj), s_Aij[0], kBlkSz);
          for (uint32_t r = 0u; r < kB; ++r)
            for (uint32_t c = 0u; c < kB; ++c)
              rhs[r] -= s_Aij[0][r][c] * s_x[bj * kB + c];
        }
      tlb_read (nullptr, blk_va (bi, bi), s_Aij[0], kBlkSz);
      lu_solve_vec (s_Aij[0], rhs, &s_x[bi * kB]);
    }
  uint32_t solve_ms = static_cast<uint32_t> (
      (static_cast<uint64_t> (app_cycles () - t0) * 1000ull) / app_cpu_hz ());

  float max_err = 0.0f;
  for (uint32_t i = 0u; i < kN; ++i)
    {
      float e = std::fabs (s_x[i] - s_x_true[i]);
      if (e > max_err) max_err = e;
    }

  char s_err[24];
  fmt_sci (s_err, sizeof (s_err), static_cast<double> (max_err));
  aprintf ("  300x300 float hw-FPU solved in %lu ms (c0=%lu c1=%lu MMs, max_err=%s)\n",
           (unsigned long)solve_ms, (unsigned long)s_mm_cnt[0],
           (unsigned long)s_mm_cnt[1], s_err);
  check (max_err < 1e-5f, "300x300 float max_err < 1e-5");
  check (s_mm_cnt[0] > 0u && s_mm_cnt[1] > 0u, "both cores executed block MMs");

  tlb_munmap (mat, kMatSz);
}

/* -------------------------------------------------------------------------
 * Linker-script VRAM arrays (placed in 0x60000000..0x6FFFFFFF by demo.ld,
 * auto-mapped by tlb_uos_smp_init() — 0 bytes of SRAM consumed at boot!)
 * ------------------------------------------------------------------------- */

/* 18 MB static demand-zero matrix in .vram_bss! */
TLB_VRAM_BSS static double g_vram_matrix[1500][1500];

/* 8 KB Flash-backed Copy-on-Write initialized lookup table in .vram_data! */
TLB_VRAM_DATA static uint32_t g_vram_cow_lut[2048] = {
  0x10203040u, 0x50607080u, 0x90A0B0C0u, 0xD0E0F001u
};

/* -------------------------------------------------------------------------
 * Stage 7: Linker-Script VRAM (.vram_bss 18 MB + .vram_data Flash CoW)
 *          & Big C++ new[]/delete[] + C malloc()/free() via MMAP_THRESHOLD
 * ------------------------------------------------------------------------- */

static void
run_stage7_vram_sections_and_new_delete (void)
{
  aprintf ("\n[Stage 7] Linker VRAM (.vram_bss 18 MB, .vram_data CoW) & Big C++ new[]/delete[]\n");

  /* 7A. Linker-placed 18 MB static matrix in .vram_bss (0x60000000+) */
  uintptr_t mat_addr = reinterpret_cast<uintptr_t> (g_vram_matrix);
  check (mat_addr >= 0x60000000u && mat_addr < 0x70000000u,
         ".vram_bss 18 MB static double[1500][1500] linked in VRAM");
  check (g_vram_matrix[0][0] == 0.0 && g_vram_matrix[1499][1499] == 0.0,
         ".vram_bss demand-zeroed on first read");
  g_vram_matrix[0][0]       = 123.456;
  g_vram_matrix[750][750]   = -987.654;
  g_vram_matrix[1499][1499] = 3.1415926535;
  check (g_vram_matrix[0][0] == 123.456 && g_vram_matrix[750][750] == -987.654
             && g_vram_matrix[1499][1499] == 3.1415926535,
         ".vram_bss 18 MB direct C++ 2D indexing R/W");
  aprintf ("  .vram_bss  g_vram_matrix[1500][1500] (18 MB) @ 0x%08lx: ok\n",
           static_cast<unsigned long> (mat_addr));

  /* 7B. Linker-placed Flash-backed CoW .vram_data */
  uintptr_t lut_addr = reinterpret_cast<uintptr_t> (g_vram_cow_lut);
  check (lut_addr >= 0x60000000u && lut_addr < 0x70000000u,
         ".vram_data linked in VRAM");
  check (g_vram_cow_lut[0] == 0x10203040u && g_vram_cow_lut[3] == 0xD0E0F001u,
         ".vram_data initial values paged from Flash");
  tlb_stats_t st_cow0, st_cow1;
  tlb_stats_get (&st_cow0);
  g_vram_cow_lut[0]    = 0xC0FFEE01u; /* triggers Copy-on-Write! */
  g_vram_cow_lut[2047] = 0xC0FFEE02u;
  tlb_stats_get (&st_cow1);
  check (g_vram_cow_lut[0] == 0xC0FFEE01u && g_vram_cow_lut[3] == 0xD0E0F001u
             && g_vram_cow_lut[2047] == 0xC0FFEE02u,
         ".vram_data CoW write preserves untouched Flash entries");
  check (st_cow1.cow_copies >= st_cow0.cow_copies + 2u,
         ".vram_data triggered real Copy-on-Write page breaks");
  aprintf ("  .vram_data g_vram_cow_lut[2048] (Flash CoW) @ 0x%08lx: +%lu CoW copies\n",
           static_cast<unsigned long> (lut_addr),
           static_cast<unsigned long> (st_cow1.cow_copies - st_cow0.cow_copies));

  /* 7C. Small C++ new[] (< 8 KB threshold) stays in fast SRAM! */
  int*      small_arr = new int[32]; /* 128 B */
  uintptr_t small_va  = reinterpret_cast<uintptr_t> (small_arr);
  check (small_arr != nullptr && small_va >= 0x20000000u
             && small_va < 0x20082000u,
         "small new int[32] (128 B) allocated in fast SRAM");
  small_arr[0]  = 42;
  small_arr[31] = 99;
  delete[] small_arr;

  /* 7D. BIG C++ new[] / delete[]: 16 MB float tensor (4,194,304 floats)!
   *     Automatically routed to VRAM + microSD swap + trailing guard page! */
  constexpr size_t kFloats = 4u * 1024u * 1024u; /* 16 MiB! */
  tlb_stats_t      st_n0, st_n1;
  tlb_stats_get (&st_n0);

  uint32_t t0     = app_cycles ();
  float*   tensor = new float[kFloats];
  uint32_t new_us = static_cast<uint32_t> (
      (static_cast<uint64_t> (app_cycles () - t0) * 1000000ull) / app_cpu_hz ());
  uintptr_t tens_va = reinterpret_cast<uintptr_t> (tensor);
  check (tensor != nullptr && tens_va >= 0x60000000u && tens_va < 0x70000000u,
         "new float[4M] (16 MiB) routed to VRAM");

  /* Touch 40 pages spread across the full 16 MiB (> 32 SRAM frames -> SD swap!) */
  constexpr uint32_t kTouchPages = 40u;
  constexpr size_t   kStrideF    = (384u << 10) / sizeof (float); /* 384 KB stride */
  for (uint32_t i = 0u; i < kTouchPages; ++i)
    tensor[i * kStrideF] = static_cast<float> (i) * 1.5f + 0.25f;
  tensor[kFloats - 1u] = 777.5f; /* very last element at +16 MiB - 4 B */

  uint32_t bad = 0u;
  for (uint32_t i = 0u; i < kTouchPages; ++i)
    if (tensor[i * kStrideF] != static_cast<float> (i) * 1.5f + 0.25f)
      bad++;
  if (tensor[kFloats - 1u] != 777.5f)
    bad++;
  check (bad == 0u, "16 MiB new float[4M] verified across live SD swap");

  /* Deliberate out-of-bounds write at tensor[4M] hits automatic guard page! */
  s_segv.count = 0u;
  tlb_set_segv_hook (segv_skip_hook, &s_segv);
  volatile float* guard_ptr
      = reinterpret_cast<volatile float*> (tens_va + kFloats * sizeof (float));
  *guard_ptr = -1.0f; /* 1 float past 16 MiB -> guard page! */
  tlb_set_segv_hook (nullptr, nullptr);
  check (s_segv.count == 1u && s_segv.last_reason == TLB_FAULT_UNMAPPED,
         "new float[4M] overflow caught by automatic trailing guard page");

  delete[] tensor;
  tlb_stats_get (&st_n1);
  check (st_n1.swap_outs > st_n0.swap_outs && st_n1.swap_ins > st_n0.swap_ins,
         "16 MiB new[]/delete[] exercised live microSD swap");
  aprintf ("  new float[4M] (16 MiB) @ 0x%08lx in %lu us: swap out=%lu in=%lu, guard=ok, delete[]=ok\n",
           static_cast<unsigned long> (tens_va),
           static_cast<unsigned long> (new_us),
           static_cast<unsigned long> (st_n1.swap_outs - st_n0.swap_outs),
           static_cast<unsigned long> (st_n1.swap_ins - st_n0.swap_ins));

  /* 7E. BIG C malloc(32 MiB) / free() */
  uint8_t*  blob    = static_cast<uint8_t*> (std::malloc (32u << 20));
  uintptr_t blob_va = reinterpret_cast<uintptr_t> (blob);
  check (blob != nullptr && blob_va >= 0x60000000u && blob_va < 0x70000000u,
         "std::malloc(32 MiB) routed to VRAM");
  blob[0]               = 0xABu;
  blob[(32u << 20) - 1] = 0xCDu;
  check (blob[0] == 0xABu && blob[(32u << 20) - 1] == 0xCDu,
         "std::malloc(32 MiB) endpoints R/W");
  std::free (blob);
  aprintf ("  std::malloc(32 MiB)    @ 0x%08lx: endpoints R/W ok, std::free()=ok\n",
           static_cast<unsigned long> (blob_va));

  /* Drop dirty pages from static .vram_bss/.vram_data so final frame check
   * verifies zero leaked frames/L2 tables from dynamic allocations! */
  tlb_madvise (g_vram_matrix, sizeof (g_vram_matrix), TLB_MADV_DONTNEED);
  tlb_madvise (g_vram_cow_lut, sizeof (g_vram_cow_lut), TLB_MADV_DONTNEED);
}

/* -------------------------------------------------------------------------
 * os_main
 * ------------------------------------------------------------------------- */

int
os_main (int argc, char* argv[])
{
  (void)argc;
  (void)argv;

  aprintf ("\n================================================================\n");
  aprintf ("  libtlb_smmu.a + µOS++ IIIe SMP (2-Core) Verification & Bench\n");
  aprintf ("================================================================\n");
  aprintf ("clk_sys %u MHz, window 256 MB (2-level L1/L2), Soft-TLB %ux%u=%u/core, PSRAM %s\n",
           (unsigned)(app_cpu_hz () / 1000000u), (unsigned)TLB_SETS,
           (unsigned)TLB_WAYS, (unsigned)TLB_ENTRIES_PER_CPU,
           tlb_uos_psram_ok () ? "8 MB ok" : "FAIL");

  /* One-call Core 1 launch (creates idle1 + starts Core 1 + enables IPIs). */
  tlb_uos_smp_launch_core1 ();
  aprintf ("µOS++ IIIe SMP: Core 0 + Core 1 active.\n");

  /* One-call libtlb_smmu.a bring-up:
   *   - 256 MB virtual window (0x60000000 - 0x6FFFFFFF)
   *   - 128 KB SRAM frame pool (32 x 4 KB)
   *   - 256 x 2 KB L2 page tables auto-placed in PSRAM (0 B SRAM L2 overhead!)
   *   - 1 GB microSD swap with automatic startup cleanup! */
  tlb_uos_cfg_t cfg;
  std::memset (&cfg, 0, sizeof (cfg));
  cfg.frames                = s_frames;
  cfg.nframes               = FRAMES_KB >> 2;
  cfg.swap_kind             = TLB_SWAP_SDCARD;
  cfg.clean_sd_swap         = true;
  cfg.malloc_vram_threshold = 8192u; /* malloc/new >= 8 KB -> 256 MB VRAM! */

  tlb_sd_info_t sd;
  int           rc = tlb_uos_smp_init (&cfg, &sd);
  check (rc == TLB_OK, "tlb_uos_smp_init(SD swap + PSRAM L2 pool + clean)");
  if (rc != TLB_OK)
    {
      aprintf ("init failed: %d\nRESULT: FAIL\n", rc);
      app_exit (1);
    }
  aprintf ("microSD: SPI1 %lu.%lu MHz, swap %lu MiB (MBR part 0x%02x, cleaned at boot)\n",
           (unsigned long)(sd.spi_hz / 1000000u),
           (unsigned long)((sd.spi_hz / 100000u) % 10u),
           (unsigned long)(sd.swap_bytes >> 20), (unsigned)sd.part_type);

  run_stage1_sparse_and_vmalloc ();
  run_stage2_tlb_benchmark ();
  run_stage3_and_4_smp ();
  run_stage5_persistent_and_madvise (sd);
  run_stage6_mini_solver ();
  run_stage7_vram_sections_and_new_delete ();

  tlb_stats_t    st;
  tlb_sd_stats_t sds;
  tlb_stats_get (&st);
  tlb_sd_stats_get (&sds);
  check (sds.errors == 0u, "zero microSD I/O errors");
  check (st.free_frames == (FRAMES_KB >> 2), "zero leaked SRAM frames");
  /* Static .vram_bss/.vram_data retain only the 5 L2 tables for their 5 touched
   * 1 MB regions; all dynamic mmap/new/malloc L2 tables are reclaimed! */
  check (st.l2_in_use <= 5u, "zero leaked dynamic L2 page tables");

  aprintf ("\nTotals: checks %d pass / %d fail | SD %lu rd / %lu wr (%lu err) | "
           "frames %lu/%lu free | L2 in_use %lu\n",
           s_pass, s_fail, (unsigned long)sds.read_pages,
           (unsigned long)sds.write_pages, (unsigned long)sds.errors,
           (unsigned long)st.free_frames, (unsigned long)(FRAMES_KB >> 2),
           (unsigned long)st.l2_in_use);
  aprintf ("RESULT: %s\n", (s_fail == 0) ? "PASS" : "FAIL");
  app_exit (s_fail == 0 ? 0 : 1);
  return 0;
}
