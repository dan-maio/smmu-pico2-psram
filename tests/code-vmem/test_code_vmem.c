/*
 * Host test for the executable-code arena core (tlb_smmu/code_vmem.c).
 * Build and run with `make -C tests/code-vmem test`.
 */
#include <tlb_smmu/code_vmem.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARENA_PAGES 128u
#define BACKING_PAGES 1024u

static uint8_t g_arena[ARENA_PAGES * CODE_VMEM_PAGE_SIZE]
    __attribute__ ((aligned (CODE_VMEM_PAGE_SIZE)));
static uint8_t g_staging[CODE_VMEM_PAGE_SIZE]
    __attribute__ ((aligned (CODE_VMEM_PAGE_SIZE)));
static uint8_t* g_backing;
static code_page_t g_pages[ARENA_PAGES];
static unsigned g_checks;
static unsigned g_failed;

#define CHECK(cond, msg)                                                      \
  do                                                                          \
    {                                                                         \
      g_checks++;                                                             \
      if (!(cond))                                                            \
        {                                                                     \
          g_failed++;                                                         \
          fprintf (stderr, "FAIL line %d: %s\n", __LINE__, msg);              \
        }                                                                     \
    }                                                                         \
  while (0)

typedef struct
{
  code_vmem_t* vm;
  unsigned     reads;
  unsigned     installs;
  unsigned     verifies;
  int          fail_read_ref;
  uintptr_t    fail_install_addr;
  uintptr_t    fail_verify_addr;
  int          reentrant_enable;
  uint32_t     reentrant_ref;
  uintptr_t    reentrant_pc;
  code_fault_result_t reentrant_result;
  int          deny_evict;
  uint16_t     deny_owner;
  uint32_t     deny_page;
} mock_t;

static int
mock_read (void* ctx, uint32_t ref, void* dst)
{
  mock_t* m = (mock_t*)ctx;
  m->reads++;
  if (m->reentrant_enable && (uintptr_t)ref == (uintptr_t)m->reentrant_ref)
    {
      m->reentrant_enable = 0;
      m->reentrant_result = code_vmem_fault (m->vm, m->reentrant_pc);
    }
  if (m->fail_read_ref >= 0 && (uint32_t)m->fail_read_ref == ref)
    return -1;
  memcpy (dst, g_backing + (size_t)ref * CODE_VMEM_PAGE_SIZE,
          CODE_VMEM_PAGE_SIZE);
  return 0;
}

static int
mock_install (void* ctx, uintptr_t addr, const void* src, uint32_t len)
{
  mock_t* m = (mock_t*)ctx;
  m->installs++;
  if (m->fail_install_addr != 0u && m->fail_install_addr == addr)
    return -1;
  memcpy ((void*)addr, src, len);
  return 0;
}

static int
mock_can_evict (void* ctx, uint16_t owner, uint32_t span_page)
{
  mock_t* m = (mock_t*)ctx;
  if (m->deny_evict && m->deny_owner == owner && m->deny_page == span_page)
    return 0;
  return 1;
}

static int
mock_verify (void* ctx, uintptr_t addr, const void* src, uint32_t len)
{
  mock_t* m = (mock_t*)ctx;
  m->verifies++;
  if (m->fail_verify_addr != 0u && m->fail_verify_addr == addr)
    return -1;
  return memcmp ((const void*)addr, src, len) == 0 ? 0 : -1;
}

static void
fill_backing (void)
{
  for (uint32_t r = 0u; r < BACKING_PAGES; ++r)
    {
      uint8_t* p = g_backing + (size_t)r * CODE_VMEM_PAGE_SIZE;
      for (uint32_t i = 0u; i < CODE_VMEM_PAGE_SIZE; ++i)
        p[i] = (uint8_t) ((r * 13u) ^ (i * 7u) ^ (i >> 8) ^ 0x5Au);
    }
}

static void
mock_reset (mock_t* m, code_vmem_t* vm)
{
  memset (m, 0, sizeof *m);
  m->vm             = vm;
  m->fail_read_ref  = -1;
  m->reentrant_ref  = 0u;
  m->reentrant_pc   = 0u;
}

static int
mock_init (code_vmem_t* vm, mock_t* m, uint32_t pages, uint8_t isa,
           int with_verify)
{
  mock_reset (m, vm);
  code_vmem_ops_t ops = { mock_read, mock_install,
                         with_verify ? mock_verify : NULL, mock_can_evict };
  return code_vmem_init (vm, (uintptr_t)g_arena, pages, g_pages, isa,
                         g_staging, &ops, m);
}

static void
check_invariant (const code_vmem_t* vm, const char* where)
{
  code_vmem_stats_t s;
  code_vmem_stats_get (vm, &s);
  const uint32_t sum = s.free_pages + s.stubbed_pages + s.loading_pages
                       + s.resident_pages + s.faulted_pages;
  if (sum != s.total_pages)
    {
      g_failed++;
      fprintf (stderr, "FAIL invariant at %s: sum=%u total=%u\n", where,
               (unsigned)sum, (unsigned)s.total_pages);
    }
  g_checks++;
}

static void
check_arm_stubs (uintptr_t base, uint32_t pages, const char* msg)
{
  const uint8_t* p = (const uint8_t*)base;
  int            ok = 1;
  for (uint32_t i = 0u; i < pages * CODE_VMEM_PAGE_SIZE; i += 2u)
    if (p[i] != 0x00u || p[i + 1] != 0xDEu)
      {
        ok = 0;
        break;
      }
  CHECK (ok, msg);
}

static void
test_init_and_alloc (void)
{
  code_vmem_t vm;
  mock_t      m;
  code_vmem_ops_t ops = { mock_read, mock_install, mock_verify, NULL };
  memset (&vm, 0, sizeof vm);
  CHECK (code_vmem_init (NULL, (uintptr_t)g_arena, 4u, g_pages,
                         CODE_VMEM_ISA_ARM, g_staging, &ops, &m)
             == CODE_VMEM_E_INVAL,
         "init rejects NULL vm");
  CHECK (code_vmem_init (&vm, (uintptr_t)g_arena + 1u, 4u, g_pages,
                         CODE_VMEM_ISA_ARM, g_staging, &ops, &m)
             == CODE_VMEM_E_INVAL,
         "init rejects unaligned base");
  CHECK (code_vmem_init (&vm, (uintptr_t)g_arena, 0u, g_pages,
                         CODE_VMEM_ISA_ARM, g_staging, &ops, &m)
             == CODE_VMEM_E_INVAL,
         "init rejects zero pages");
  CHECK (code_vmem_init (&vm, (uintptr_t)g_arena, 4u, g_pages, 99u, g_staging,
                         &ops, &m)
             == CODE_VMEM_E_INVAL,
         "init rejects unknown ISA");
  ops.read_page = NULL;
  CHECK (code_vmem_init (&vm, (uintptr_t)g_arena, 4u, g_pages,
                         CODE_VMEM_ISA_ARM, g_staging, &ops, &m)
             == CODE_VMEM_E_INVAL,
         "init rejects missing read callback");

  CHECK (mock_init (&vm, &m, ARENA_PAGES, CODE_VMEM_ISA_ARM, 1)
             == CODE_VMEM_OK,
         "ARM arena init succeeds");
  check_invariant (&vm, "init");
  code_vmem_stats_t s;
  code_vmem_stats_get (&vm, &s);
  CHECK (s.total_pages == ARENA_PAGES && s.free_pages == ARENA_PAGES
             && s.alloc_spans == 0u && s.faults == 0u,
         "initial stats are empty");
  CHECK (code_vmem_page_state (&vm, (uintptr_t)g_arena) == CODE_PAGE_FREE,
         "initial page is FREE");
  CHECK (code_vmem_page_state (&vm, (uintptr_t)g_arena - 4096u) == -1,
         "page_state rejects lower outside address");
  CHECK (code_vmem_page_state (&vm,
                               (uintptr_t)g_arena
                                   + ARENA_PAGES * CODE_VMEM_PAGE_SIZE)
             == -1,
         "page_state rejects upper outside address");
  CHECK (code_vmem_fault (&vm, (uintptr_t)g_arena) == CODE_FAULT_NOT_OWNED,
         "fault on FREE page is NOT_OWNED");
  CHECK (code_vmem_fault (&vm, (uintptr_t)g_arena
                                    + ARENA_PAGES * CODE_VMEM_PAGE_SIZE)
             == CODE_FAULT_NOT_ARENA,
         "fault outside arena is NOT_ARENA");

  uintptr_t base = 0u;
  CHECK (code_vmem_alloc_span (&vm, 0u, 1u, 0u, &base)
             == CODE_VMEM_E_INVAL,
         "alloc rejects owner 0");
  CHECK (code_vmem_alloc_span (&vm, 1u, 0u, 0u, &base)
             == CODE_VMEM_E_INVAL,
         "alloc rejects zero pages");
  CHECK (code_vmem_alloc_span (&vm, 1u, 1u, 0u, NULL)
             == CODE_VMEM_E_INVAL,
         "alloc rejects NULL out_base");
  CHECK (code_vmem_alloc_span (&vm, 1u, ARENA_PAGES + 1u, 0u, &base)
             == CODE_VMEM_E_INVAL,
         "alloc rejects count larger than arena");
  CHECK (code_vmem_alloc_span (&vm, 1u, ARENA_PAGES + 1u, 0u, &base)
             == CODE_VMEM_E_INVAL,
         "alloc rejects oversized request without side effects");
  CHECK (code_vmem_alloc_span (&vm, 1u, 4u, 10u, &base) == CODE_VMEM_OK,
         "alloc app1 4 pages");
  CHECK (base == (uintptr_t)g_arena, "first alloc starts at arena base");
  check_invariant (&vm, "alloc");
  code_vmem_stats_get (&vm, &s);
  CHECK (s.free_pages == ARENA_PAGES - 4u && s.stubbed_pages == 4u
             && s.alloc_spans == 1u,
         "stats after app1 alloc");
  check_arm_stubs (base, 4u, "ARM alloc fills pages with 0xDE00 stubs");
  CHECK (code_vmem_page_state (&vm, base) == CODE_PAGE_STUBBED,
         "allocated page is STUBBED");
  CHECK (code_vmem_alloc_span (&vm, 1u, 1u, 0u, &base)
             == CODE_VMEM_E_EXISTS,
         "duplicate owner rejected");
  CHECK (code_vmem_alloc_span (&vm, 2u, ARENA_PAGES, 0u, &base)
             == CODE_VMEM_E_NOSPACE,
         "oversized allocation is NOSPACE");
  check_invariant (&vm, "after failed alloc");
  uintptr_t info_base = 0u;
  uint32_t  info_pages = 0u;
  CHECK (code_vmem_span_info (&vm, 1u, &info_base, &info_pages)
             == CODE_VMEM_OK
             && info_base == (uintptr_t)g_arena && info_pages == 4u,
         "span info app1");
  CHECK (code_vmem_span_info (&vm, 2u, &info_base, &info_pages)
             == CODE_VMEM_E_NOTFOUND,
         "span info missing owner");
  CHECK (code_vmem_free_span (&vm, 1u) == CODE_VMEM_OK, "free app1");
  CHECK (code_vmem_free_span (&vm, 1u) == CODE_VMEM_E_NOTFOUND,
         "free missing owner");
  check_invariant (&vm, "after free");
  code_vmem_stats_get (&vm, &s);
  CHECK (s.free_pages == ARENA_PAGES && s.stubbed_pages == 0u
             && s.free_spans == 1u,
         "stats after free");
  check_arm_stubs ((uintptr_t)g_arena, 4u,
                   "free leaves trap stubs in released pages");
}

static void
test_fault_and_loading (void)
{
  code_vmem_t vm;
  mock_t      m;
  CHECK (mock_init (&vm, &m, ARENA_PAGES, CODE_VMEM_ISA_ARM, 1)
             == CODE_VMEM_OK,
         "init for fault test");
  uintptr_t base = 0u;
  CHECK (code_vmem_alloc_span (&vm, 10u, 4u, 20u, &base) == CODE_VMEM_OK,
         "alloc app 10");
  const unsigned reads0 = m.reads;
  const unsigned inst0  = m.installs;
  const unsigned ver0   = m.verifies;

  const uintptr_t pc0 = base + 0x123u;
  CHECK (code_vmem_fault (&vm, pc0) == CODE_FAULT_LOADED,
         "fault loads STUBBED page");
  CHECK (code_vmem_page_state (&vm, pc0) == CODE_PAGE_RESIDENT,
         "page is RESIDENT after load");
  CHECK (memcmp ((const void*)base, g_backing + 20u * CODE_VMEM_PAGE_SIZE,
                 CODE_VMEM_PAGE_SIZE)
             == 0,
         "loaded bytes match backing page 0");
  CHECK (m.reads == reads0 + 1u && m.installs == inst0 + 1u
             && m.verifies == ver0 + 1u,
         "page-in invokes read/install/verify once");
  code_vmem_stats_t s;
  code_vmem_stats_get (&vm, &s);
  CHECK (s.resident_pages == 1u && s.stubbed_pages == 3u
             && s.faults == 1u && s.loads == 1u && s.load_failures == 0u,
         "stats after first page-in");
  check_invariant (&vm, "after page-in");

  CHECK (code_vmem_fault (&vm, pc0) == CODE_FAULT_REAL,
         "second fault on resident page is REAL");
  CHECK (code_vmem_fault (&vm, base + 3u * CODE_VMEM_PAGE_SIZE + 0xFFEu)
             == CODE_FAULT_LOADED,
         "fault at last halfword offset loads page 3");
  CHECK (memcmp ((const void*)(base + 3u * CODE_VMEM_PAGE_SIZE),
                 g_backing + 23u * CODE_VMEM_PAGE_SIZE, CODE_VMEM_PAGE_SIZE)
             == 0,
         "page 3 loaded from backing ref base+3");
  code_vmem_stats_get (&vm, &s);
  CHECK (s.resident_pages == 2u && s.stubbed_pages == 2u && s.loads == 2u
             && s.faults == 2u,
         "stats after two page-ins");
  check_invariant (&vm, "after second page-in");
  CHECK (code_vmem_fault (&vm, base - 2u) == CODE_FAULT_NOT_ARENA,
         "fault before arena rejected");
  CHECK (code_vmem_free_span (&vm, 10u) == CODE_VMEM_OK, "free app 10");
  CHECK (code_vmem_page_state (&vm, base) == CODE_PAGE_FREE,
         "freed page is FREE");
  check_arm_stubs (base, 4u, "free resets loaded pages to ARM stubs");
}

static void
test_multi_app_admission (void)
{
  code_vmem_t vm;
  mock_t      m;
  CHECK (mock_init (&vm, &m, ARENA_PAGES, CODE_VMEM_ISA_ARM, 0)
             == CODE_VMEM_OK,
         "init for multi-app test");
  uintptr_t a = 0u, b = 0u, c = 0u, d = 0u, e = 0u, f = 0u;
  CHECK (code_vmem_alloc_span (&vm, 21u, 40u, 0u, &a) == CODE_VMEM_OK,
         "alloc A 40 pages");
  CHECK (code_vmem_alloc_span (&vm, 22u, 20u, 40u, &b) == CODE_VMEM_OK,
         "alloc B 20 pages");
  CHECK (code_vmem_alloc_span (&vm, 23u, 40u, 60u, &c) == CODE_VMEM_OK,
         "alloc C 40 pages");
  CHECK (code_vmem_alloc_span (&vm, 24u, 28u, 100u, &d) == CODE_VMEM_OK,
         "alloc D 28 pages");
  CHECK (a == (uintptr_t)g_arena && b == a + 40u * 4096u
             && c == b + 20u * 4096u && d == c + 40u * 4096u,
         "four live apps get contiguous, non-overlapping sets");
  CHECK (code_vmem_alloc_span (&vm, 25u, 1u, 0u, &e)
             == CODE_VMEM_E_NOSPACE,
         "arena full rejects a fifth app");

  CHECK (code_vmem_free_span (&vm, 22u) == CODE_VMEM_OK,
         "free middle app B creates a 20-page hole");
  CHECK (code_vmem_alloc_span (&vm, 26u, 21u, 0u, &e)
             == CODE_VMEM_E_NOSPACE,
         "OS admission rejects 21-page app in 20-page hole");
  CHECK (code_vmem_alloc_span (&vm, 26u, 20u, 0u, &e) == CODE_VMEM_OK,
         "OS admission accepts 20-page app into hole");
  CHECK (e == b, "replacement app reuses freed span");
  CHECK (code_vmem_free_span (&vm, 23u) == CODE_VMEM_OK,
         "free app C creates a 40-page hole");
  CHECK (code_vmem_alloc_span (&vm, 27u, 41u, 0u, &f)
             == CODE_VMEM_E_NOSPACE,
         "OS admission rejects 41-page app in 40-page hole");
  CHECK (code_vmem_alloc_span (&vm, 27u, 40u, 0u, &f) == CODE_VMEM_OK,
         "OS admission accepts 40-page app");
  CHECK (f == c, "replacement app reuses C's span");
  check_invariant (&vm, "multi-app full");

  CHECK (code_vmem_free_span (&vm, 21u) == CODE_VMEM_OK, "free A");
  CHECK (code_vmem_free_span (&vm, 24u) == CODE_VMEM_OK, "free D");
  CHECK (code_vmem_free_span (&vm, 26u) == CODE_VMEM_OK, "free E");
  CHECK (code_vmem_free_span (&vm, 27u) == CODE_VMEM_OK, "free F");
  code_vmem_stats_t s;
  code_vmem_stats_get (&vm, &s);
  CHECK (s.free_pages == ARENA_PAGES && s.stubbed_pages == 0u
             && s.alloc_spans == 6u && s.free_spans == 6u,
         "all spans returned to arena free pool");
  check_invariant (&vm, "multi-app empty");
}

static void
test_failure_paths (void)
{
  code_vmem_t vm;
  mock_t      m;
  CHECK (mock_init (&vm, &m, ARENA_PAGES, CODE_VMEM_ISA_ARM, 1)
             == CODE_VMEM_OK,
         "init for failure test");
  uintptr_t base = 0u;
  CHECK (code_vmem_alloc_span (&vm, 31u, 2u, 100u, &base) == CODE_VMEM_OK,
         "alloc app 31 for read-failure test");
  m.fail_read_ref = 100;
  CHECK (code_vmem_fault (&vm, base) == CODE_FAULT_FAULTED,
         "read failure marks page FAULTED");
  CHECK (code_vmem_page_state (&vm, base) == CODE_PAGE_FAULTED,
         "page state is FAULTED");
  code_vmem_stats_t s;
  code_vmem_stats_get (&vm, &s);
  CHECK (s.faulted_pages == 1u && s.load_failures == 1u && s.loads == 0u
             && s.faults == 1u,
         "read failure stats");
  const unsigned reads_failed = m.reads;
  CHECK (code_vmem_fault (&vm, base) == CODE_FAULT_FAULTED,
         "fault on FAULTED page stays FAULTED");
  CHECK (m.reads == reads_failed, "FAULTED page is not retried");
  check_invariant (&vm, "read failure");

  m.fail_read_ref = -1;
  CHECK (code_vmem_fault (&vm, base + CODE_VMEM_PAGE_SIZE)
             == CODE_FAULT_LOADED,
         "second page in same span still loads");
  CHECK (code_vmem_free_span (&vm, 31u) == CODE_VMEM_OK,
         "free app with FAULTED page");
  check_invariant (&vm, "after freeing failed app");

  /* Install failure. */
  CHECK (code_vmem_alloc_span (&vm, 32u, 1u, 200u, &base) == CODE_VMEM_OK,
         "alloc app 32 for install-failure test");
  m.fail_install_addr = base;
  CHECK (code_vmem_fault (&vm, base) == CODE_FAULT_FAULTED,
         "install failure marks page FAULTED");
  m.fail_install_addr = 0u;
  CHECK (code_vmem_free_span (&vm, 32u) == CODE_VMEM_OK,
         "free after install failure");

  /* Verify failure. */
  CHECK (code_vmem_alloc_span (&vm, 33u, 1u, 300u, &base) == CODE_VMEM_OK,
         "alloc app 33 for verify-failure test");
  m.fail_verify_addr = base;
  CHECK (code_vmem_fault (&vm, base) == CODE_FAULT_FAULTED,
         "verify failure marks page FAULTED");
  m.fail_verify_addr = 0u;
  code_vmem_stats_get (&vm, &s);
  CHECK (s.load_failures == 3u, "three recorded load failures");
  CHECK (code_vmem_free_span (&vm, 33u) == CODE_VMEM_OK,
         "free after verify failure");
  check_invariant (&vm, "all failure paths");
}

static void
test_reentrant_busy (void)
{
  code_vmem_t vm;
  mock_t      m;
  CHECK (mock_init (&vm, &m, ARENA_PAGES, CODE_VMEM_ISA_ARM, 0)
             == CODE_VMEM_OK,
         "init for busy test");
  uintptr_t base = 0u;
  CHECK (code_vmem_alloc_span (&vm, 41u, 1u, 500u, &base) == CODE_VMEM_OK,
         "alloc app 41");
  m.reentrant_enable = 1;
  m.reentrant_ref    = 500u;
  m.reentrant_pc     = base;
  CHECK (code_vmem_fault (&vm, base) == CODE_FAULT_LOADED,
         "outer fault loads page");
  CHECK (m.reentrant_result == CODE_FAULT_BUSY,
         "reentrant fault sees LOADING/BUSY");
  code_vmem_stats_t s;
  code_vmem_stats_get (&vm, &s);
  CHECK (s.loads == 1u && s.faults == 1u && s.loading_pages == 0u,
         "BUSY attempt did not count as a second load");
  CHECK (code_vmem_free_span (&vm, 41u) == CODE_VMEM_OK, "free app 41");
}

static void
test_fixed_span (void)
{
  code_vmem_t vm;
  mock_t      m;
  CHECK (mock_init (&vm, &m, 16u, CODE_VMEM_ISA_ARM, 0) == CODE_VMEM_OK,
         "init for fixed-span test");
  const uintptr_t base = (uintptr_t)g_arena + 4u * CODE_VMEM_PAGE_SIZE;
  uintptr_t       got  = 0u;
  CHECK (code_vmem_alloc_span_at (&vm, 71u, base, 4u, 50u, &got)
             == CODE_VMEM_OK
             && got == base,
         "alloc at fixed arena address");
  CHECK (code_vmem_page_state (&vm, base) == CODE_PAGE_STUBBED,
         "fixed span is stubbed");
  CHECK (code_vmem_alloc_span_at (&vm, 72u, base, 1u, 60u, &got)
             == CODE_VMEM_E_NOSPACE,
         "fixed span occupied returns NOSPACE");
  CHECK (code_vmem_alloc_span_at (&vm, 72u, base + 1u, 1u, 60u, &got)
             == CODE_VMEM_E_INVAL,
         "fixed span rejects unaligned base");
  CHECK (code_vmem_alloc_span_at (&vm, 72u, (uintptr_t)g_arena
                                               + 20u * CODE_VMEM_PAGE_SIZE,
                                  1u, 60u, &got)
             == CODE_VMEM_E_INVAL,
         "fixed span rejects outside base");
  CHECK (code_vmem_free_span (&vm, 71u) == CODE_VMEM_OK,
         "free fixed span");
  CHECK (code_vmem_alloc_span_at (&vm, 73u, base, 4u, 70u, &got)
             == CODE_VMEM_OK
             && got == base,
         "freed fixed span is reusable");
  CHECK (code_vmem_free_span (&vm, 73u) == CODE_VMEM_OK,
         "free fixed span again");
  check_invariant (&vm, "fixed span end");
}

static void
test_mark_resident (void)
{
  code_vmem_t vm;
  mock_t      m;
  CHECK (mock_init (&vm, &m, ARENA_PAGES, CODE_VMEM_ISA_ARM, 1)
             == CODE_VMEM_OK,
         "init for mark_resident test");
  uintptr_t base = 0u;
  CHECK (code_vmem_alloc_span (&vm, 61u, 3u, 700u, &base) == CODE_VMEM_OK,
         "alloc app 61");
  CHECK (code_vmem_mark_resident (&vm, 99u, 0u) == CODE_VMEM_E_NOTFOUND,
         "mark_resident rejects unknown owner");
  CHECK (code_vmem_mark_resident (&vm, 61u, 3u) == CODE_VMEM_E_INVAL,
         "mark_resident rejects page past span");
  CHECK (code_vmem_mark_resident (&vm, 61u, 1u) == CODE_VMEM_OK,
         "mark_resident marks fixed page");
  CHECK (code_vmem_page_state (&vm, base + CODE_VMEM_PAGE_SIZE)
             == CODE_PAGE_RESIDENT,
         "marked page is RESIDENT");
  CHECK (code_vmem_mark_resident (&vm, 61u, 1u) == CODE_VMEM_E_INVAL,
         "mark_resident rejects already resident page");
  code_vmem_stats_t s;
  code_vmem_stats_get (&vm, &s);
  CHECK (s.resident_pages == 1u && s.stubbed_pages == 2u && s.loads == 0u
             && s.faults == 0u,
         "mark_resident does not count a fault or load");
  check_invariant (&vm, "after mark_resident");
  CHECK (code_vmem_free_span (&vm, 61u) == CODE_VMEM_OK,
         "free app 61 after mark");
  check_arm_stubs (base, 3u, "free resets fixed page to stubs");
}

static void
test_riscv (void)
{
  code_vmem_t vm;
  mock_t      m;
  CHECK (mock_init (&vm, &m, 16u, CODE_VMEM_ISA_RISCV, 0) == CODE_VMEM_OK,
         "RISC-V arena init");
  uintptr_t base = 0u;
  CHECK (code_vmem_alloc_span (&vm, 51u, 2u, 600u, &base) == CODE_VMEM_OK,
         "RISC-V alloc");
  const uint8_t* p = (const uint8_t*)base;
  int            zero = 1;
  for (uint32_t i = 0u; i < 2u * CODE_VMEM_PAGE_SIZE; ++i)
    if (p[i] != 0u)
      {
        zero = 0;
        break;
      }
  CHECK (zero, "RISC-V alloc fills pages with 0x0000 stubs");
  CHECK (code_vmem_fault (&vm, base + 0x80u) == CODE_FAULT_LOADED,
         "RISC-V fault loads page");
  CHECK (memcmp ((const void*)base, g_backing + 600u * CODE_VMEM_PAGE_SIZE,
                 CODE_VMEM_PAGE_SIZE)
             == 0,
         "RISC-V loaded bytes match backing");
  CHECK (code_vmem_free_span (&vm, 51u) == CODE_VMEM_OK,
         "RISC-V free span");
  CHECK (code_vmem_page_state (&vm, base) == CODE_PAGE_FREE,
         "RISC-V freed page is FREE");
  check_invariant (&vm, "RISC-V end");
}

static void
test_eviction_lru_and_crc (void)
{
  code_vmem_t vm;
  mock_t      m;
  CHECK (mock_init (&vm, &m, 16u, CODE_VMEM_ISA_ARM, 1) == CODE_VMEM_OK,
         "init for eviction test");
  uintptr_t base = 0u;
  CHECK (code_vmem_alloc_span (&vm, 81u, 4u, 900u, &base) == CODE_VMEM_OK,
         "alloc app 81 for eviction");
  CHECK (code_vmem_mark_resident (&vm, 81u, 0u) == CODE_VMEM_OK,
         "pin fixed page 0");
  CHECK (code_vmem_set_evict_limit (&vm, 2u) == CODE_VMEM_OK,
         "set resident limit 2");
  CHECK (code_vmem_fault (&vm, base + 1u * CODE_VMEM_PAGE_SIZE)
             == CODE_FAULT_LOADED,
         "load page 1 (pinned + 1 = limit 2)");
  CHECK (code_vmem_fault (&vm, base + 2u * CODE_VMEM_PAGE_SIZE)
             == CODE_FAULT_LOADED,
         "load page 2 evicts LRU page 1");
  CHECK (code_vmem_page_state (&vm, base + 1u * CODE_VMEM_PAGE_SIZE)
             == CODE_PAGE_STUBBED,
         "LRU page 1 became a trap stub");
  CHECK (code_vmem_page_state (&vm, base + 2u * CODE_VMEM_PAGE_SIZE)
             == CODE_PAGE_RESIDENT,
         "new page 2 is resident");
  CHECK (code_vmem_page_state (&vm, base) == CODE_PAGE_RESIDENT,
         "pinned fixed page 0 was not evicted");
  CHECK (code_vmem_fault (&vm, base + 1u * CODE_VMEM_PAGE_SIZE)
             == CODE_FAULT_LOADED,
         "evicted page refills on next fault");
  CHECK (code_vmem_evict_page (&vm, 81u, 0u) == CODE_VMEM_E_NOTFOUND,
         "explicit eviction skips pinned page");
  CHECK (code_vmem_set_pinned (&vm, 81u, 0u, 0) == CODE_VMEM_OK,
         "unpin fixed page");
  CHECK (code_vmem_set_evict_limit (&vm, 0u) == CODE_VMEM_OK,
         "disable automatic eviction");
  m.deny_evict = 1;
  m.deny_owner = 81u;
  m.deny_page  = 0u;
  CHECK (code_vmem_evict_page (&vm, 81u, 0u) == CODE_VMEM_E_NOTFOUND,
         "can_evict callback blocks eviction of an active page");
  m.deny_evict = 0;
  CHECK (code_vmem_evict_page (&vm, 81u, 0u) == CODE_VMEM_OK,
         "explicit eviction stubs unpinned page");
  CHECK (code_vmem_evict_page (&vm, 81u, 0u) == CODE_VMEM_E_NOTFOUND,
         "second explicit eviction is not found");
  code_vmem_stats_t s;
  code_vmem_stats_get (&vm, &s);
  CHECK (s.evictions >= 3u && s.busy == 0u, "eviction stats");
  check_invariant (&vm, "eviction end");
  CHECK (code_vmem_free_span (&vm, 81u) == CODE_VMEM_OK, "free app 81");

  unsigned char vec[10] = "123456789";
  CHECK (code_vmem_crc32 (vec, 9u) == 0xCBF43926u, "CRC-32 known vector");
  unsigned char z[4] = { 0u, 0u, 0u, 0u };
  CHECK (code_vmem_crc32 (z, 4u) == 0x2144DF1Cu, "CRC-32 four zero bytes");
  CHECK (code_vmem_crc32 (z, 0u) == 0u, "CRC-32 empty buffer is 0");
}

static void
test_mixed_isa_spans (void)
{
  code_vmem_t vm;
  mock_t      m;
  CHECK (mock_init (&vm, &m, 16u, CODE_VMEM_ISA_ARM, 1) == CODE_VMEM_OK,
         "init mixed-ISA arena");
  uintptr_t a = 0u, b = 0u;
  CHECK (code_vmem_alloc_span_isa (&vm, 91u, 2u, 100u, CODE_VMEM_ISA_ARM,
                                   &a)
             == CODE_VMEM_OK,
         "alloc ARM span in ARM-arena");
  check_arm_stubs (a, 2u, "ARM span filled with Thumb UDF stubs");
  CHECK (code_vmem_alloc_span_isa (&vm, 92u, 2u, 200u, CODE_VMEM_ISA_RISCV,
                                   &b)
             == CODE_VMEM_OK,
         "alloc RISC-V span in the same arena");
  const uint8_t* rp = (const uint8_t*)b;
  int            rz = 1;
  for (uint32_t i = 0u; i < 2u * CODE_VMEM_PAGE_SIZE; ++i)
    if (rp[i] != 0u)
      {
        rz = 0;
        break;
      }
  CHECK (rz, "RISC-V span filled with 0x0000 illegal-instruction stubs");
  CHECK (code_vmem_fault (&vm, b + 7u) == CODE_FAULT_LOADED,
         "RISC-V page faults independently of ARM span");
  CHECK (code_vmem_evict_page (&vm, 92u, 0u) == CODE_VMEM_OK,
         "evict RISC-V page");
  CHECK (rp[0] == 0u && rp[1] == 0u,
         "evicted RISC-V page restored to 0x0000 stub");
  CHECK (code_vmem_evict_page (&vm, 91u, 0u) == CODE_VMEM_E_NOTFOUND,
         "stubbed ARM page is not evictable");
  CHECK (code_vmem_alloc_span_isa (&vm, 93u, 1u, 300u, 99u, &a)
             == CODE_VMEM_E_INVAL,
         "invalid ISA rejected");
  CHECK (code_vmem_free_span (&vm, 92u) == CODE_VMEM_OK,
         "free RISC-V span fills its own stub ISA");
  rz = 1;
  for (uint32_t i = 0u; i < 2u * CODE_VMEM_PAGE_SIZE; ++i)
    if (rp[i] != 0u)
      {
        rz = 0;
        break;
      }
  CHECK (rz, "freed span still 0x0000");
  CHECK (code_vmem_free_span (&vm, 91u) == CODE_VMEM_OK,
         "free ARM span");
  check_arm_stubs (a, 2u, "freed ARM span left as Thumb UDF stubs");
  check_invariant (&vm, "mixed ISA end");
}

static void
test_overlay_remap (void)
{
  code_vmem_t vm;
  mock_t      m;
  CHECK (mock_init (&vm, &m, 16u, CODE_VMEM_ISA_ARM, 1) == CODE_VMEM_OK,
         "init overlay arena");
  uintptr_t base = 0u;
  CHECK (code_vmem_alloc_span (&vm, 95u, 8u, 100u, &base) == CODE_VMEM_OK,
         "alloc 8-page span with overlay window");
  CHECK (code_vmem_mark_resident (&vm, 95u, 0u) == CODE_VMEM_OK,
         "pin main fixed page");
  CHECK (code_vmem_fault (&vm, base + CODE_VMEM_PAGE_SIZE) == CODE_FAULT_LOADED,
         "load main page 1");
  CHECK (code_vmem_remap_pages (&vm, 95u, 4u, 4u, 3u, 200u,
                                CODE_VMEM_ISA_ARM)
             == CODE_VMEM_OK,
         "remap overlay window pages 4..7 to backing 200");
  CHECK (code_vmem_page_state (&vm, base + 0u * CODE_VMEM_PAGE_SIZE)
             == CODE_PAGE_RESIDENT,
         "main fixed page 0 stays resident across remap");
  CHECK (code_vmem_page_state (&vm, base + 1u * CODE_VMEM_PAGE_SIZE)
             == CODE_PAGE_RESIDENT,
         "main RX page 1 stays resident across remap");
  for (uint32_t pg = 4u; pg < 8u; ++pg)
    CHECK (code_vmem_page_state (&vm, base + pg * CODE_VMEM_PAGE_SIZE)
               == CODE_PAGE_STUBBED,
           "overlay window page begins as trap stub");
  CHECK (code_vmem_fault (&vm, base + 5u * CODE_VMEM_PAGE_SIZE + 0x40u)
             == CODE_FAULT_LOADED,
         "overlay page faults in from new backing");
  CHECK (memcmp ((const void*)(base + 5u * CODE_VMEM_PAGE_SIZE),
                 g_backing + 201u * CODE_VMEM_PAGE_SIZE,
                 CODE_VMEM_PAGE_SIZE)
             == 0,
         "overlay page bytes come from backing 201");
  CHECK (code_vmem_evict_page (&vm, 95u, 0u) == CODE_VMEM_E_NOTFOUND,
         "main pinned page is still not evictable");
  CHECK (code_vmem_set_evict_limit (&vm, 2u) == CODE_VMEM_OK,
         "limit resident pages before replacing overlay");
  CHECK (code_vmem_remap_pages (&vm, 95u, 4u, 4u, 2u, 300u,
                                CODE_VMEM_ISA_ARM)
             == CODE_VMEM_OK,
         "second overlay remap replaces resident overlay pages");
  CHECK (code_vmem_page_state (&vm, base + 5u * CODE_VMEM_PAGE_SIZE)
             == CODE_PAGE_STUBBED,
         "previously resident overlay page is a trap stub again");
  CHECK (code_vmem_fault (&vm, base + 4u * CODE_VMEM_PAGE_SIZE)
             == CODE_FAULT_LOADED,
         "second overlay page 0 faults from backing 300");
  CHECK (memcmp ((const void*)(base + 4u * CODE_VMEM_PAGE_SIZE),
                 g_backing + 300u * CODE_VMEM_PAGE_SIZE,
                 CODE_VMEM_PAGE_SIZE)
             == 0,
         "second overlay bytes come from backing 300");
  CHECK (code_vmem_remap_pages (&vm, 95u, 4u, 4u, 5u, 0u,
                                CODE_VMEM_ISA_ARM)
             == CODE_VMEM_E_INVAL,
         "remap rejects used_pages > slot_pages");
  CHECK (code_vmem_remap_pages (&vm, 95u, 15u, 2u, 1u, 0u,
                                CODE_VMEM_ISA_ARM)
             == CODE_VMEM_E_INVAL,
         "remap rejects a window past the span end");
  CHECK (code_vmem_remap_pages (&vm, 95u, 4u, 1u, 1u, 0u, 99u)
             == CODE_VMEM_E_INVAL,
         "remap rejects an unknown ISA");
  CHECK (code_vmem_remap_pages (&vm, 96u, 4u, 1u, 1u, 0u,
                                CODE_VMEM_ISA_ARM)
             == CODE_VMEM_E_NOTFOUND,
         "remap rejects an unknown owner");
  CHECK (code_vmem_set_evict_limit (&vm, 0u) == CODE_VMEM_OK,
         "disable eviction limit after overlay test");
  CHECK (code_vmem_free_span (&vm, 95u) == CODE_VMEM_OK,
         "free span with overlay window");
  code_vmem_stats_t s;
  code_vmem_stats_get (&vm, &s);
  CHECK (s.free_pages == s.total_pages && s.resident_pages == 0u
             && s.stubbed_pages == 0u,
         "overlay span cleanup returns every page");
  check_invariant (&vm, "overlay remap end");
}

int
main (void)
{
  g_backing = (uint8_t*)malloc ((size_t)BACKING_PAGES * CODE_VMEM_PAGE_SIZE);
  if (g_backing == NULL)
    {
      fprintf (stderr, "out of memory\n");
      return 1;
    }
  fill_backing ();

  test_init_and_alloc ();
  test_fault_and_loading ();
  test_multi_app_admission ();
  test_failure_paths ();
  test_reentrant_busy ();
  test_fixed_span ();
  test_mark_resident ();
  test_eviction_lru_and_crc ();
  test_riscv ();
  test_mixed_isa_spans ();
  test_overlay_remap ();

  free (g_backing);
  printf ("code-vmem host test: %u checks, %u failed\n", g_checks, g_failed);
  return g_failed == 0u ? 0 : 1;
}
