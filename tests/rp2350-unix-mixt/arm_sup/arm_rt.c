/*
 * arm_rt.c - The C++ runtime of ARM .ELF guest apps, in arm_sup (Core 1).
 *
 * The same runtime the ARM root gives its native .ELF apps (main.cpp,
 * ELF_NATIVE_RT), for the apps that run on Core 1 of the RISC-V root:
 *   - malloc/free and new/delete on the slot heap (the rest of the app's
 *     slot image, [heap_lo, heap_hi) from Core 0);
 *   - atexit / __aeabi_atexit / __cxa_atexit, run when app_entry returns;
 *   - __cxa_guard_* for function-local statics;
 *   - the constructors (.init_array) before app_entry, the destructors
 *     (.fini_array) after;
 *   - C++ exceptions and RTTI (libsupc++ and the ARM EHABI unwinder).
 * Core 1 runs one guest at a time and switches only when the guest calls
 * yield/sleep (cooperative): no locks are needed. The task is g_cur_slot.
 * The names are exported to the apps by arm_exports.c.
 */

#include "../../rp2350-unix-lite/unix_abi.h"
#include "../shared/guest_bridge.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern uint32_t         g_cur_slot;
extern const unix_api_t g_arm_api;
extern void arm_user_enter (uint32_t entry, const unix_api_t* api, uint32_t arg);
void                    arm_task_finish (uint32_t slot, int32_t rc);

/* Per task: the heap bounds and the atexit list. */
#define RT_HEAP_RGNS 4u /* the heap grows by up to 4 regions */
uint8_t* arm_heap_grow (uint32_t need, uint32_t* got);

typedef struct
{
  uint8_t* heap_lo;
  uint8_t* heap_hi;
  /* The regions the heap grew by (RV_RPC_HEAP_GROW): Core 0 frees them
   * when the process ends. */
  uint32_t nrgn;
  struct
  {
    uint8_t* lo;
    uint8_t* hi;
  } rgn[RT_HEAP_RGNS];
  uint32_t natx;
  struct
  {
    void (*fn) (void*);
    void* arg;
  } atx[5]; /* atexit: 5 per task (fits the 20 KB; the test apps use 2 at most) */
} arm_rt_task_t;

/* At the bottom of the supervisor's stack (arm_sup.ld: .bss_stk). */
static arm_rt_task_t g_rt[RV_MAX_TASKS] __attribute__ ((section (".bss_stk")));
static uint32_t*     g_eh[RV_MAX_TASKS]; /* C++ exception state (step 2, below), then errno: on the task's stack */

/* errno, one per task (newlib's __errno: libc-arm.lib uses it). */
int*
__errno (void)
{
  return (int*)&g_eh[g_cur_slot][3];
}

/* User mode (arm_fault_handler): of the regions the task's heap grew by,
 * the one with va, as MPU region 5 (RBAR, *rlar: read, write, no
 * execution); 0 if none. A region is 32-byte aligned (Core 0's areas). */
uint32_t
arm_rt_rgn (uint32_t va, uint32_t* rlar)
{
  const arm_rt_task_t* r = &g_rt[g_cur_slot];
  for (uint32_t i = 0u; i < r->nrgn; ++i)
    if (va - (uint32_t)(uintptr_t)r->rgn[i].lo < (uint32_t)(r->rgn[i].hi - r->rgn[i].lo))
      {
        *rlar = (((uint32_t)(uintptr_t)r->rgn[i].hi - 1u) & ~31u) | 1u;
        return (uint32_t)(uintptr_t)r->rgn[i].lo | 3u;
      }
  return 0u;
}

/* A line of the runtime, from the task's stack: the pointers of a task in
 * user mode are checked (its supervisor, Core 0), and this is its memory. */
static void
rt_say (const char* a, const char* b)
{
  char     m[96];
  uint32_t n = 0u;
  for (; *a && n < sizeof m - 2u; ++a)
    m[n++] = *a;
  for (; b && *b && n < sizeof m - 2u; ++b)
    m[n++] = *b;
  m[n++] = '\n';
  m[n]   = '\0';
  g_arm_api.puts (m);
}

/* A fatal error in the app (out of memory in new, pure virtual call): say
 * so and end the task, as if it returned -1. */
__attribute__ ((noreturn)) static void
rt_fatal (const char* what)
{
  rt_say ("\n[ARM guest] fatal: ", what);
  arm_task_finish (g_cur_slot, -1);
  for (;;)
    ;
}

/* ---- slot heap: blocks of [8-byte header | payload], first fit; free
 * neighbours merge while searching (as app_heap_* in main.cpp). ---- */

typedef struct
{
  uint32_t size; /* payload bytes, a multiple of 8 */
  uint32_t used;
} blk_t;

/* A region [lo, hi) as one free block; its usable end (lo if too small). */
static uint8_t*
rgn_init (uint8_t* lo, uint8_t* hi)
{
  if (hi > lo && (uint32_t)(hi - lo) >= 2u * sizeof (blk_t))
    {
      blk_t* b = (blk_t*)lo;
      b->size  = ((uint32_t)(hi - lo) - sizeof (blk_t)) & ~7u;
      b->used  = 0u;
      return hi;
    }
  return lo; /* no heap */
}

static void
heap_init (arm_rt_task_t* r, uint32_t lo_addr, uint32_t hi_addr)
{
  uint8_t* lo = (uint8_t*)(uintptr_t)((lo_addr + 7u) & ~7u);
  r->heap_lo  = lo;
  r->heap_hi  = rgn_init (lo, (uint8_t*)(uintptr_t)hi_addr);
  r->nrgn     = 0u; /* an earlier task's regions went with its process */
}

/* The block of ptr: in the first region or a grown one; null if none. */
static blk_t*
heap_block (arm_rt_task_t* r, void* ptr)
{
  uint8_t* q = (uint8_t*)ptr;
  if (!ptr)
    return NULL;
  if (q >= r->heap_lo + sizeof (blk_t) && q < r->heap_hi)
    return (blk_t*)(q - sizeof (blk_t));
  for (uint32_t i = 0u; i < r->nrgn; ++i)
    if (q >= r->rgn[i].lo + sizeof (blk_t) && q < r->rgn[i].hi)
      return (blk_t*)(q - sizeof (blk_t));
  return NULL;
}

/* First fit in [lo, hi), merging the free blocks it walks over. */
static void*
rgn_alloc (uint8_t* lo, uint8_t* hi, uint32_t want)
{
  uint8_t* at = lo;
  while (at + sizeof (blk_t) <= hi)
    {
      blk_t* b = (blk_t*)at;
      if (!b->used)
        {
          for (;;) /* merge the free blocks that follow */
            {
              uint8_t* nx = at + sizeof (blk_t) + b->size;
              if (nx + sizeof (blk_t) > hi)
                break;
              blk_t* nb = (blk_t*)nx;
              if (nb->used)
                break;
              b->size += sizeof (blk_t) + nb->size;
            }
          if (b->size >= want)
            {
              if (b->size >= want + 2u * sizeof (blk_t))
                {
                  blk_t* rest = (blk_t*)(at + sizeof (blk_t) + want);
                  rest->size  = b->size - want - sizeof (blk_t);
                  rest->used  = 0u;
                  b->size     = want;
                }
              b->used = 1u;
              return at + sizeof (blk_t);
            }
        }
      at += sizeof (blk_t) + b->size;
    }
  return NULL;
}

/* The first region, then the grown ones; none with room: one more region
 * from Core 0 (the SRAM pool, else the PSRAM heap area), as a native
 * app's heap grows (docs/dynamic_design.md 10.5, step 4). */
void*
malloc (size_t n)
{
  arm_rt_task_t* r = &g_rt[g_cur_slot];
  if (n > (16u << 20)) /* more than any area */
    return NULL;
  uint32_t want = ((uint32_t)n + 7u) & ~7u;
  if (want == 0u)
    want = 8u;
  void* q = rgn_alloc (r->heap_lo, r->heap_hi, want);
  for (uint32_t i = 0u; q == NULL && i < r->nrgn; ++i)
    q = rgn_alloc (r->rgn[i].lo, r->rgn[i].hi, want);
  if (q != NULL || r->nrgn >= RT_HEAP_RGNS)
    return q;
  uint32_t got = 0u;
  uint8_t* lo  = arm_heap_grow (want + 2u * (uint32_t)sizeof (blk_t), &got);
  if (lo == NULL)
    return NULL;
  uint8_t* hi = rgn_init (lo, lo + (got & ~7u));
  r->rgn[r->nrgn].lo = lo;
  r->rgn[r->nrgn].hi = hi;
  r->nrgn++;
  return rgn_alloc (lo, hi, want);
}

void
free (void* ptr)
{
  blk_t* b = heap_block (&g_rt[g_cur_slot], ptr);
  if (b)
    b->used = 0u;
}

void*
calloc (size_t n, size_t sz)
{
  if (sz && n > (size_t)-1 / sz)
    return NULL;
  void* q = malloc (n * sz);
  if (q)
    memset (q, 0, n * sz);
  return q;
}

void*
realloc (void* old, size_t n)
{
  if (!old)
    return malloc (n);
  if (n == 0u)
    {
      free (old);
      return NULL;
    }
  blk_t* b = heap_block (&g_rt[g_cur_slot], old);
  if (!b)
    return NULL;
  if (b->size >= n)
    return old;
  void* q = malloc (n);
  if (q)
    {
      memcpy (q, old, b->size);
      free (old);
    }
  return q;
}

/* ---- C++ allocation. operator new must not return null without
 * exceptions: out of memory ends the app. The nothrow forms return null. */

void*
_Znwj (size_t n) /* operator new */
{
  void* q = malloc (n);
  if (!q)
    rt_fatal ("out of memory in operator new (the heap is full and cannot grow)");
  return q;
}
void*
_Znaj (size_t n) /* operator new[] */
{
  return _Znwj (n);
}
/* std::nothrow, the object `new (std::nothrow)` names (an empty struct). */
const unsigned char _ZSt7nothrow = 0u;

void*
_ZnwjRKSt9nothrow_t (size_t n, const void* nt)
{
  (void)nt;
  return malloc (n);
}
void
_ZdlPv (void* p) /* operator delete */
{
  free (p);
}
/* nothrow new[] and the other forms of delete: the same code (their size
 * or nothrow argument is not used). One body each saves the 20 KB. */
__asm__ (".globl _ZnajRKSt9nothrow_t, _ZdaPv, _ZdlPvj, _ZdaPvj, _ZdlPvRKSt9nothrow_t, _ZdaPvRKSt9nothrow_t\n\t"
         ".thumb_set _ZnajRKSt9nothrow_t, _ZnwjRKSt9nothrow_t\n\t"
         ".thumb_set _ZdaPv, _ZdlPv\n\t"
         ".thumb_set _ZdlPvj, _ZdlPv\n\t"
         ".thumb_set _ZdaPvj, _ZdlPv\n\t"
         ".thumb_set _ZdlPvRKSt9nothrow_t, _ZdlPv\n\t"
         ".thumb_set _ZdaPvRKSt9nothrow_t, _ZdlPv");

void
__cxa_pure_virtual (void)
{
  rt_fatal ("pure virtual function called");
}
void
__cxa_deleted_virtual (void)
{
  rt_fatal ("deleted virtual function called");
}

/* ---- global destructors: GCC registers them with __aeabi_atexit (ARM
 * EABI), __cxa_atexit or atexit; they run in reverse order. ---- */

static int
atexit_add (void (*fn) (void*), void* arg)
{
  arm_rt_task_t* r = &g_rt[g_cur_slot];
  if (r->natx >= sizeof (r->atx) / sizeof (r->atx[0]))
    return -1;
  r->atx[r->natx].fn  = fn;
  r->atx[r->natx].arg = arg;
  r->natx++;
  return 0;
}
int
__aeabi_atexit (void* arg, void (*fn) (void*), void* dso)
{
  (void)dso;
  return atexit_add (fn, arg);
}
int
__cxa_atexit (void (*fn) (void*), void* arg, void* dso)
{
  (void)dso;
  return atexit_add (fn, arg);
}
int
atexit (void (*fn) (void))
{
  return atexit_add ((void (*) (void*))fn, NULL);
}
uint32_t __dso_handle; /* only its address is used */

/* ---- function-local statics: one task runs at a time on Core 1. ---- */

int
__cxa_guard_acquire (uint32_t* g)
{
  return (*g & 1u) ? 0 : 1; /* 1: the caller constructs, then release */
}
void
__cxa_guard_release (uint32_t* g)
{
  *g = 1u;
}
void
__cxa_guard_abort (uint32_t* g)
{
  (void)g;
}

/* ---- the task: constructors, app_entry, destructors ---- */

static void
run_array (uint32_t base, uint32_t count, int reverse)
{
  const uint32_t* a = (const uint32_t*)(uintptr_t)base;
  for (uint32_t k = 0u; k < count; ++k)
    {
      uint32_t f = a[reverse ? count - 1u - k : k];
      if (f != 0u && f != 0xFFFFFFFFu)
        ((void (*) (void))(uintptr_t)f) ();
    }
}

/* The task's end: its atexit functions, its destructors, then its
 * libraries' (in reverse constructor order); never returns. In user mode
 * its return from app_entry comes here, privileged (arm_fault_handler). */
void __attribute__ ((noreturn))
arm_task_exit (uint32_t slot, int32_t rc)
{
  rv_task_slot_t* t = &GUEST_BRIDGE->tasks[slot];
  arm_rt_task_t*  r = &g_rt[slot];
  while (r->natx > 0u)
    {
      r->natx--;
      r->atx[r->natx].fn (r->atx[r->natx].arg);
    }
  run_array (t->fini_base, t->fini_count, 1);
  lib_hdr_t* h = (lib_hdr_t*)(uintptr_t)t->lib_hdr;
  uint32_t   n = (h && h->nlibs <= LIB_HDR_MAX) ? h->nlibs : 0u;
  for (uint32_t i = n; i > 0u; --i)
    run_array (h->rt[i - 1u].fini_base, h->rt[i - 1u].fini_count, 1);
  arm_task_finish (slot, rc);
  for (;;)
    ;
}

/* Called by arm_task_trampoline on the task's own stack; never returns. */
void
arm_task_run (uint32_t slot)
{
  rv_task_slot_t* t     = &GUEST_BRIDGE->tasks[slot];
  arm_rt_task_t*  r     = &g_rt[slot];
  uint32_t        eh[4] = { 0u, 0u, 0u, 0u }; /* its own, also in user mode; [3]: errno */
  r->natx               = 0u;
  g_eh[slot]            = eh;
  heap_init (r, t->heap_lo, t->heap_hi);

  /* Its libraries (docs/libraries.md): their __unix_sys, then their
   * constructors, a library after those it imports from. */
  lib_hdr_t* h = (lib_hdr_t*)(uintptr_t)t->lib_hdr;
  uint32_t   n = (h && h->nlibs <= LIB_HDR_MAX) ? h->nlibs : 0u;
  if (h)
    h->sys = (uint32_t)(uintptr_t)&g_arm_api;
  for (uint32_t i = 0u; i < n; ++i)
    run_array (h->rt[i].init_base, h->rt[i].init_count, 0);
  run_array (t->init_base, t->init_count, 0);
  int32_t (*entry) (const unix_api_t*, uint32_t)
      = (int32_t (*) (const unix_api_t*, uint32_t))(uintptr_t)((t->code_addr
                                                                + t->entry_off)
                                                               | 1u);
  if (t->user[1]) /* user mode: never returns (arm_fault_handler ends it) */
    {
      const unix_api_t api = g_arm_api; /* on its stack: what it may read */
      if (h)
        h->sys = (uint32_t)(uintptr_t)&api; /* its libraries' too */
      arm_user_enter ((uint32_t)(uintptr_t)entry, &api, t->arg);
    }
  int32_t rc = entry (&g_arm_api, t->arg);
  arm_task_exit (slot, rc);
}

/* exit (code) of libc-arm.lib (newlib's _exit): as a return from main. */
void
__unix_exit (int code)
{
  arm_task_exit (g_cur_slot, code);
}

/* ---- C++ exceptions and RTTI (step 2). arm_sup links the full libsupc++
 * (the nano one has no unwind tables) and libgcc's ARM EHABI unwinder, and
 * replaces the parts that would share state between tasks or use a heap
 * of their own (as main.cpp does for native apps):
 *   - __cxa_get_globals(_fast): one state per task;
 *   - __cxa_allocate_exception / __cxa_free_exception: on the slot heap;
 *   - the terminate handler: an uncaught exception ends the task;
 *   - __gnu_Unwind_Find_exidx: the app's sorted .ARM.exidx table (from
 *     Core 0, which the loader built) for a PC in its image, else
 *     arm_sup's own (libsupc++'s __cxa_throw and friends). ---- */

#include <unwind.h>

/* libsupc++'s header before each exception object (ARM EHABI
 * __cxa_refcounted_exception), 128 B as in main.cpp. */
typedef struct
{
  int                   reference_count;
  void*                 type;
  void*                 destructor;
  void*                 unexpected_handler;
  void*                 terminate_handler;
  void*                 next_exception;
  int                   handler_count;
  void*                 next_propagating;
  int                   propagation_count;
  _Unwind_Control_Block unwind_header;
} cxa_header_t;
_Static_assert (sizeof (cxa_header_t) == 128u, "C++ exception header: the ABI layout changed");

/* g_eh (above): caught list, uncaught count, propagating list. */

void*
__cxa_get_globals (void)
{
  return g_eh[g_cur_slot];
}
__asm__ (".globl __cxa_get_globals_fast\n\t.thumb_set __cxa_get_globals_fast, __cxa_get_globals");

void*
__cxa_allocate_exception (size_t thrown_size)
{
  void* h = malloc (sizeof (cxa_header_t) + thrown_size);
  if (!h)
    rt_fatal ("out of memory for a C++ exception");
  memset (h, 0, sizeof (cxa_header_t));
  return (uint8_t*)h + sizeof (cxa_header_t);
}
void
__cxa_free_exception (void* obj)
{
  free ((uint8_t*)obj - sizeof (cxa_header_t));
}

/* __gnu_cxx::__verbose_terminate_handler: eh_terminate.o refers to it;
 * libsupc++'s own prints with stdio and demangles (48 KB). Ours ends the
 * task. */
__attribute__ ((noreturn)) void rt_terminate (void) __asm__ ("_ZN9__gnu_cxx27__verbose_terminate_handlerEv");
void
rt_terminate (void)
{
  rt_fatal ("uncaught C++ exception (std::terminate)");
}
/* libsupc++'s handler variable, __cxxabiv1::__terminate_handler. */
__attribute__ ((section (".urt_data"))) void (*rt_terminate_handler) (void) __asm__ (
    "_ZN10__cxxabiv119__terminate_handlerE")
    = rt_terminate;

void
abort (void)
{
  rt_fatal ("abort");
}

typedef struct
{
  uint32_t w0, w1;
} exidx_entry_t;
extern exidx_entry_t __exidx_start[], __exidx_end[]; /* arm_sup.ld */

uint32_t
__gnu_Unwind_Find_exidx (uint32_t pc, int* pcount)
{
  rv_task_slot_t* t = &GUEST_BRIDGE->tasks[g_cur_slot];
  /* Its libraries' code ranges (lib_hdr_t: shared libraries, in flash). */
  const lib_hdr_t* h = (const lib_hdr_t*)(uintptr_t)t->lib_hdr;
  if (h != 0 && h->nx <= LIB_HDR_MAX)
    for (uint32_t i = 0u; i < h->nx; ++i)
      if (pc - h->x[i].code < h->x[i].size)
        {
          *pcount = (int)h->x[i].count;
          return h->x[i].exidx;
        }
  /* Its libraries' code follows the app's (both in the PSRAM app area,
   * below the slot heap in SRAM): theirs first. */
  if (t->lib_exidx_count && pc - t->lib_code < t->heap_lo - t->lib_code)
    {
      *pcount = (int)t->lib_exidx_count;
      return t->lib_exidx_base;
    }
  if (t->exidx_count && pc - t->code_addr < t->heap_lo - t->code_addr)
    {
      *pcount = (int)t->exidx_count;
      return t->exidx_base;
    }
  *pcount = (int)(__exidx_end - __exidx_start);
  return (uint32_t)(uintptr_t)__exidx_start;
}

/* User mode: may a fetch fault at pc (Thumb bit set) run privileged (the
 * gate, arm_fault_handler)? A function of the export table: those apps
 * import, and those libsupc++ and the unwinder call that use the
 * supervisor's data. The runtime block's never fault: apps run them. */
extern const uint32_t arm_sup_export_tab[]; /* arm_exports.c: count, addresses */
int
arm_rt_gate (uint32_t pc)
{
  for (uint32_t i = 1u; i <= arm_sup_export_tab[0]; ++i)
    if (pc == arm_sup_export_tab[i] && (pc & 1u))
      return 1;
  return 0;
}
