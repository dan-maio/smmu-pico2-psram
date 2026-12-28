/*
 * rv_rt.c - The C and C++ runtime of RISC-V .ELF guest apps, in rv_sup
 * (Core 1 of the ARM root).
 *
 * The same runtime the RISC-V root gives its native .ELF apps (main.cpp,
 * ELF_NATIVE_RT) and arm_sup gives ARM guests (arm_rt.c):
 *   - malloc/free and new/delete on the slot heap ([heap_lo, heap_hi) from
 *     Core 0);
 *   - exit (__unix_exit), errno and atexit / __cxa_atexit, per task;
 *   - __cxa_guard_* for function-local statics;
 *   - the constructors (.init_array) before app_entry, the destructors
 *     (.fini_array) after, its libraries' around them;
 *   - C++ exceptions and RTTI: libsupc++ and libgcc's DWARF unwinder. Each
 *     module (app, library) registers its frame tables from crtbegin.o's
 *     constructor; rv_sup keeps the list per task and drops what is left
 *     when the task ends.
 * Core 1 runs one guest at a time and switches only when the guest calls
 * yield/sleep (cooperative): no locks are needed. The task is g_cur_slot.
 * The names are exported to the apps by rv_exports.c.
 */

#include "../unix_abi.h"
#include "rv_bridge.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern uint32_t         g_cur_slot;
extern const unix_api_t g_rv_api;
void                    rv_task_finish (uint32_t slot, int32_t rc);
void                    rv_user_enter (uint32_t entry, const unix_api_t* api, uint32_t arg);

#define RT_MAX_FRAMES (LIB_HDR_MAX + 2u) /* the app, its libraries, spare */

/* Per task: the heap bounds, the atexit list, errno, the C++ exception
 * state, the frame tables its modules registered. */
#define RT_HEAP_RGNS 4u /* the heap grows by up to 4 regions */
uint8_t* rv_heap_grow (uint32_t need, uint32_t* got);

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
  } atx[16];
  int*        err; /* errno, on the task's stack (rv_task_run) */
  uint32_t*   eh; /* C++ exception state, on the task's stack (rv_task_run) */
  uint32_t    nframes;
  const void* frames[RT_MAX_FRAMES];
} rv_rt_task_t;

static rv_rt_task_t g_rt[RV_MAX_TASKS];

void rv_rt_task_drop (uint32_t slot);

/* A line of the runtime, from the task's stack: the pointers of a task in
 * user mode are checked (its supervisor, Core 0), and this is its memory. */
__attribute__ ((section (".xip_text"), noinline)) static void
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
  g_rv_api.puts (m);
}

/* A fatal error in the app (out of memory in new, pure virtual call,
 * uncaught exception): say so and end the task, as if it returned -1. */
__attribute__ ((noreturn, section (".xip_text"), noinline)) static void
rt_fatal (const char* what)
{
  rt_say ("\n[RISC-V guest] fatal: ", what);
  rv_task_finish (g_cur_slot, -1);
  for (;;)
    ;
}

/* ---- slot heap: blocks of [8-byte header | payload], first fit; free
 * neighbours merge while searching (as arm_rt.c and main.cpp). ---- */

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
heap_init (rv_rt_task_t* r, uint32_t lo_addr, uint32_t hi_addr)
{
  uint8_t* lo = (uint8_t*)(uintptr_t)((lo_addr + 7u) & ~7u);
  r->heap_lo  = lo;
  r->heap_hi  = rgn_init (lo, (uint8_t*)(uintptr_t)hi_addr);
  r->nrgn     = 0u; /* an earlier task's regions went with its process */
}

/* The block of ptr: in the first region or a grown one; null if none. */
static blk_t*
heap_block (rv_rt_task_t* r, void* ptr)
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
  rv_rt_task_t* r = &g_rt[g_cur_slot];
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
  uint8_t* lo  = rv_heap_grow (want + 2u * (uint32_t)sizeof (blk_t), &got);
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

/* libgcc's frame lookup sorts each table into a malloc'd array the first
 * time; here that array would come from whichever task throws first and
 * vanish with it. Its copy in rv_sup (unwind-dw2-fde.o, renamed at build
 * time) gets no memory and searches the tables linearly instead. */
void*
rt_fde_malloc (size_t n)
{
  (void)n;
  return NULL;
}
void
rt_fde_free (void* p)
{
  (void)p;
}

/* ---- C++ allocation. operator new must not return null: out of memory
 * ends the app. The nothrow forms return null. ---- */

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
void*
_ZnajRKSt9nothrow_t (size_t n, const void* nt)
{
  (void)nt;
  return malloc (n);
}
void
_ZdlPv (void* p) /* operator delete */
{
  free (p);
}
void
_ZdaPv (void* p)
{
  free (p);
}
void
_ZdlPvj (void* p, size_t n)
{
  (void)n;
  free (p);
}
void
_ZdaPvj (void* p, size_t n)
{
  (void)n;
  free (p);
}
void
_ZdlPvRKSt9nothrow_t (void* p, const void* nt)
{
  (void)nt;
  free (p);
}
void
_ZdaPvRKSt9nothrow_t (void* p, const void* nt)
{
  (void)nt;
  free (p);
}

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

/* ---- global destructors (__cxa_atexit or atexit), in reverse order ---- */

static int
atexit_add (void (*fn) (void*), void* arg)
{
  rv_rt_task_t* r = &g_rt[g_cur_slot];
  if (r->natx >= sizeof (r->atx) / sizeof (r->atx[0]))
    return -1;
  r->atx[r->natx].fn  = fn;
  r->atx[r->natx].arg = arg;
  r->natx++;
  return 0;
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

/* errno, one per task (newlib's __errno: libc-riscv.lib uses it). */
int*
__errno (void)
{
  return g_rt[g_cur_slot].err;
}

/* User mode (rv_user_trap): of the regions the task's heap grew by, the
 * one with va: [*lo, *hi); 0 if none. */
int
rv_rt_rgn (uint32_t va, uint32_t* lo, uint32_t* hi)
{
  const rv_rt_task_t* r = &g_rt[g_cur_slot];
  for (uint32_t i = 0u; i < r->nrgn; ++i)
    if (va - (uint32_t)(uintptr_t)r->rgn[i].lo < (uint32_t)(r->rgn[i].hi - r->rgn[i].lo))
      {
        *lo = (uint32_t)(uintptr_t)r->rgn[i].lo;
        *hi = ((uint32_t)(uintptr_t)r->rgn[i].hi + 31u) & ~31u;
        return 1;
      }
  return 0;
}

void
abort (void)
{
  rt_fatal ("abort");
}

/* libsupc++ and libgcc may assert; newlib's would pull in stdio. */
void
__assert_func (const char* file, int line, const char* func, const char* expr)
{
  (void)file;
  (void)line;
  (void)func;
  (void)expr;
  rt_fatal ("assertion failed");
}

/* ---- the frame tables of the task's modules. The exported names are
 * these (the link wraps __register_frame_info / __deregister_frame_info);
 * they keep the task's list and call libgcc's. ---- */

extern void  __real___register_frame_info (const void* begin, void* ob);
extern void* __real___deregister_frame_info (const void* begin);

void
__wrap___register_frame_info (const void* begin, void* ob)
{
  rv_rt_task_t* r = &g_rt[g_cur_slot];
  if (r->nframes >= RT_MAX_FRAMES)
    {
      rt_say ("[RISC-V guest] too many modules with exceptions: frames not registered", NULL);
      return;
    }
  r->frames[r->nframes++] = begin;
  __real___register_frame_info (begin, ob);
}

void*
__wrap___deregister_frame_info (const void* begin)
{
  rv_rt_task_t* r = &g_rt[g_cur_slot];
  for (uint32_t i = 0u; i < r->nframes; ++i)
    if (r->frames[i] == begin)
      {
        r->frames[i] = r->frames[--r->nframes];
        return __real___deregister_frame_info (begin);
      }
  return NULL;
}

/* The tables a task left (killed, a fault, an uncaught exception): before
 * its memory is reused. */
void
rv_rt_task_drop (uint32_t slot)
{
  rv_rt_task_t* r = &g_rt[slot];
  while (r->nframes > 0u)
    (void)__real___deregister_frame_info (r->frames[--r->nframes]);
}

/* rv_sup's own tables (rv_sup.ld): libsupc++'s and the unwinder's. */
extern const char __eh_frame_start[];
extern void (*const __rv_init_start[]) (void);
extern void (*const __rv_init_end[]) (void);

static int
rt_no_frame (void* ctx, void* arg)
{
  (void)ctx;
  (void)arg;
  return 5; /* _URC_END_OF_STACK */
}
extern int _Unwind_Backtrace (int (*) (void*, void*), void*);

/* At start, in flash (as libgcc, which it calls). The unwinder fills its
 * table of register sizes at its first use: here, so that a task in user
 * mode, which may only read it (rv_user_trap), finds it filled. */
__attribute__ ((section (".xip_text"), noinline)) void
rv_rt_init (void)
{
  static uint32_t ob[8]; /* libgcc's struct object (24 B) */
  __real___register_frame_info (__eh_frame_start, ob);
  for (void (*const* f) (void) = __rv_init_start; f < __rv_init_end; ++f)
    (*f) ();
  (void)_Unwind_Backtrace (rt_no_frame, 0);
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
 * libraries' (in reverse constructor order); never returns. In flash, as
 * rv_task_run. In user mode its return from app_entry comes here, in
 * M-mode (rv_user_trap). */
void __attribute__ ((noreturn, section (".xip_text"), noinline))
rv_task_exit (uint32_t slot, int32_t rc)
{
  rv_task_slot_t* t = &RV_BRIDGE->tasks[slot];
  rv_rt_task_t*   r = &g_rt[slot];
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
  rv_task_finish (slot, rc);
  for (;;)
    ;
}

/* Called by rv_task_trampoline on the task's own stack; never returns. In
 * flash: only the task runs it, and its code is in flash too. */
__attribute__ ((section (".xip_text"), noinline)) void
rv_task_run (uint32_t slot)
{
  rv_task_slot_t* t     = &RV_BRIDGE->tasks[slot];
  rv_rt_task_t*   r     = &g_rt[slot];
  uint32_t        eh[3] = { 0u, 0u, 0u }; /* its own, also in user mode */
  rv_rt_task_drop (slot); /* what an earlier task of the slot left */
  r->natx = 0u;
  int err = 0;
  r->err  = &err;
  r->eh   = eh;
  heap_init (r, t->heap_lo, t->heap_hi);

  /* Its libraries (docs/libraries.md): their __unix_sys, then their
   * constructors, a library after those it imports from. */
  lib_hdr_t* h = (lib_hdr_t*)(uintptr_t)t->lib_hdr;
  uint32_t   n = (h && h->nlibs <= LIB_HDR_MAX) ? h->nlibs : 0u;
  if (h)
    h->sys = (uint32_t)(uintptr_t)&g_rv_api;
  for (uint32_t i = 0u; i < n; ++i)
    run_array (h->rt[i].init_base, h->rt[i].init_count, 0);
  run_array (t->init_base, t->init_count, 0);
  int32_t (*entry) (const unix_api_t*, uint32_t)
      = (int32_t (*) (const unix_api_t*, uint32_t))(uintptr_t)(t->code_addr + t->entry_off);
  if (t->user[1]) /* user mode: never returns (rv_user_trap ends it) */
    {
      const unix_api_t api = g_rv_api; /* on its stack: what it may read */
      if (h)
        h->sys = (uint32_t)(uintptr_t)&api; /* its libraries' too */
      rv_user_enter ((uint32_t)(uintptr_t)entry, &api, t->arg);
    }
  int32_t rc = entry (&g_rv_api, t->arg);
  rv_task_exit (slot, rc);
}

/* exit (code) of libc-riscv.lib (newlib's _exit): as a return from main. */
void
__unix_exit (int code)
{
  rv_task_exit (g_cur_slot, code);
}

/* ---- C++ exceptions (libsupc++), as main.cpp does for native apps:
 *   - __cxa_get_globals(_fast): one state per task;
 *   - __cxa_allocate_exception / __cxa_free_exception: on the slot heap;
 *   - the terminate handler: an uncaught exception ends the task. ---- */

/* libsupc++'s header before each exception object: 96 B on RISC-V, as in
 * main.cpp (this toolchain's eh_alloc.o: addi a0, a0, 96). */
#define CXA_HEADER 96u

void*
__cxa_get_globals (void)
{
  return g_rt[g_cur_slot].eh;
}
__asm__ (".globl __cxa_get_globals_fast\n\t.set __cxa_get_globals_fast, __cxa_get_globals");

void*
__cxa_allocate_exception (size_t thrown_size)
{
  void* h = malloc (CXA_HEADER + thrown_size);
  if (!h)
    rt_fatal ("out of memory for a C++ exception");
  memset (h, 0, CXA_HEADER);
  return (uint8_t*)h + CXA_HEADER;
}
void
__cxa_free_exception (void* obj)
{
  free ((uint8_t*)obj - CXA_HEADER);
}

/* __gnu_cxx::__verbose_terminate_handler: eh_terminate.o refers to it
 * (libsupc++'s own would pull in the demangler). Ours ends the task. */
__attribute__ ((noreturn)) void rt_terminate (void) __asm__ ("_ZN9__gnu_cxx27__verbose_terminate_handlerEv");
void
rt_terminate (void)
{
  rt_fatal ("uncaught C++ exception (std::terminate)");
}
/* libsupc++'s handler variable, __cxxabiv1::__terminate_handler. */
void (*rt_terminate_handler) (void) __asm__ ("_ZN10__cxxabiv119__terminate_handlerE") = rt_terminate;

/* The unwinder's frame lookup goes through this (the link wraps it): in
 * SRAM, so that a task in user mode, running the unwinder in flash, faults
 * here and the lookup, which changes libgcc's lists, runs in M-mode. */
extern const void* __real__Unwind_Find_FDE (void* pc, void* bases);
const void*
__wrap__Unwind_Find_FDE (void* pc, void* bases)
{
  return __real__Unwind_Find_FDE (pc, bases);
}

/* An exception's end (the link wraps it) also runs in M-mode: its cleanup
 * drops the reference count with an amoadd, which never completes for a
 * task in user mode on Core 1 of the Arm root. */
extern void __real__Unwind_DeleteException (void* exc);
void
__wrap__Unwind_DeleteException (void* exc)
{
  __real__Unwind_DeleteException (exc);
}

/* Word atomics of RISC-V .ELF apps. Those are built without the A
 * extension (elf-app.mk), so an atomic is a call, here: in SRAM, a task in
 * user mode runs it in M-mode (the gate). No hardware atomic (rv_sup has no
 * A extension either): on the WeAct, an AMO of a task in user mode on Core
 * 1 of the Arm root never completes (the guard test's amo c), so interrupts
 * off, a load and a store; all of a guest's threads run on Core 1 and Core
 * 0 does not write its variables. On the VMEM window (shared memory too)
 * Core 0 does it, as for a trapped AMO (RV_RPC_VMEM_AMO; f5: its funct5). */
int32_t rv_rpc (uint32_t op, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t* out_val);
#define RT_WIN(p) ((uint32_t)(uintptr_t)(p) - 0x60000000u < 0x10000000u)
/* Only the exported entries must be in SRAM (the gate); their bodies run
 * from flash, in M-mode (rv_sup's SRAM is full on the PiZero). */
__attribute__ ((section (".xip_text"), noinline)) static uint32_t
rt_rmw (volatile uint32_t* p, uint32_t v, uint32_t f5)
{
  uint32_t o = 0u, m;
  if (RT_WIN (p))
    {
      (void)rv_rpc (RV_RPC_VMEM_AMO, (uint32_t)(uintptr_t)p, f5, v, 0u, &o);
      return o;
    }
  __asm__ volatile ("csrrci %0, mstatus, 8" : "=r"(m)::"memory");
  o  = *p;
  *p = f5 == 0x00u ? o + v : f5 == 0x0Cu ? (o & v) : f5 == 0x08u ? (o | v) : f5 == 0x04u ? (o ^ v) : v;
  __asm__ volatile ("csrs mstatus, %0" ::"r"(m & 8u) : "memory");
  return o;
}
#define RT_AMO(op, f5, v)                                                                 \
  uint32_t rt_##op (volatile uint32_t* p, uint32_t x, int m) __asm__ ("__atomic_" #op "_4"); \
  uint32_t rt_##op (volatile uint32_t* p, uint32_t x, int m)                               \
  {                                                                                       \
    (void)m;                                                                              \
    return rt_rmw (p, v, f5);                                                             \
  }
RT_AMO (fetch_add, 0x00u, x)
RT_AMO (fetch_sub, 0x00u, 0u - x)
RT_AMO (fetch_and, 0x0Cu, x)
RT_AMO (fetch_or, 0x08u, x)
RT_AMO (fetch_xor, 0x04u, x)
RT_AMO (exchange, 0x01u, x)
#undef RT_AMO
/* Compare and exchange: on the window, a read and a write through Core 0
 * (as its lr/sc are done). */
__attribute__ ((section (".xip_text"), noinline)) static int
rt_cas_x (volatile uint32_t* p, uint32_t* e, uint32_t d)
{
  uint32_t o = 0u, m;
  if (RT_WIN (p))
    {
      (void)rv_rpc (RV_RPC_VMEM_READ, (uint32_t)(uintptr_t)p, 4u, 0u, 0u, &o);
      if (o == *e)
        return rv_rpc (RV_RPC_VMEM_WRITE, (uint32_t)(uintptr_t)p, 4u, d, 0u, 0) == 0;
      *e = o;
      return 0;
    }
  __asm__ volatile ("csrrci %0, mstatus, 8" : "=r"(m)::"memory");
  o             = *p;
  const int ok  = o == *e;
  if (ok)
    *p = d;
  else
    *e = o;
  __asm__ volatile ("csrs mstatus, %0" ::"r"(m & 8u) : "memory");
  return ok;
}
int rt_cas (volatile uint32_t* p, uint32_t* e, uint32_t d, int w, int s, int f) __asm__ ("__atomic_compare_exchange_4");
int
rt_cas (volatile uint32_t* p, uint32_t* e, uint32_t d, int w, int s, int f)
{
  (void)w, (void)s, (void)f;
  return rt_cas_x (p, e, d);
}
#undef RT_WIN

/* User mode (rv_user_trap): may a fetch fault at pc run in M-mode (the
 * gate)? A function of the export table in SRAM: those tasks import, and
 * those libsupc++ and the unwinder (in flash, which they run themselves)
 * call that use the supervisor's data. */
extern const uint32_t rv_sup_export_tab[]; /* rv_exports.c: count, addresses */
__attribute__ ((section (".xip_text"), noinline)) int
rv_rt_gate (uint32_t pc)
{
  for (uint32_t i = 1u; i <= rv_sup_export_tab[0]; ++i)
    if (pc == rv_sup_export_tab[i] && pc - 0x2007C000u < 0x2000u)
      return 1;
  return 0;
}

/* User mode: may a task read va, the C++ runtime's data (rv_user_trap)?
 * The unwinder's (its table of register sizes, filled by rv_rt_init) and
 * libsupc++'s handlers. */
extern const char __rv_urt_data[], __rv_urt_data_end[]; /* rv_sup.ld */
extern void (*rt_unexpected_handler) (void) __asm__ ("_ZN10__cxxabiv120__unexpected_handlerE");
__attribute__ ((section (".xip_text"), noinline)) int
rv_rt_data (uint32_t va)
{
  return va - (uint32_t)(uintptr_t)__rv_urt_data < (uint32_t)(__rv_urt_data_end - __rv_urt_data)
         || va == (uint32_t)(uintptr_t)&rt_terminate_handler || va == (uint32_t)(uintptr_t)&rt_unexpected_handler;
}
