/*
 * user_mode.hpp - user mode, stage 1: native apps of both roots that run
 *                 unprivileged (exec -u, or .flags = UNIX_NEEDS_USER).
 *
 * Part of main.cpp (included there, once). On ARM such an app has CONTROL.nPRIV = 1
 * and, from the MPU, only this memory: the flash (read, execute), its blocks
 * (globals and heap, stack, cached globals, library window: no execution)
 * and the 256 MB window, which traps as for every app. The rest (the OS's
 * SRAM, other apps, peripherals, the MPU itself) faults, and ends the app.
 *
 * Its thread has two stacks. The OS's one (kstack, the µOS++ thread's own)
 * is where the thread starts and where every system call runs; the app's
 * one is used in user mode only. The way in is one svc instruction, in
 * user_gate: the handler gives privilege only to a thread that comes from
 * there, and the code after it is the OS's. The way out clears it again.
 *
 * CONTROL.nPRIV and PSPLIM belong to the core, not to the frame of a
 * thread: the kernel's hook at each switch keeps them (user_switch_in).
 *
 * The exports that use the OS's data (malloc / new, atexit, static guards)
 * go through the same gate (user_gated, main.cpp). A second thread has its
 * own user_t and OS stack (user_thread_prepare), and so has each µOS++
 * thread it makes (user_uos_thread). ARM: the µOS++ API through a fault
 * gate: µOS++'s code is outside the MPU's flash region (unix.ld), a call
 * into it traps and the OS makes it with privilege (tlb_port_user_call),
 * its exported objects can be read (tlb_port_user_mem). RISC-V: U-mode,
 * PMP, ecall; the same fault gate (PMP entry 1 shuts µOS++'s code to
 * U-mode, tlb_pmp_rv.c), the M-mode CSRs of µOS++'s inline code
 * emulated (tlb_port_user_csr); the PMP also guards the stack of every
 * other native app (guard_set). C++ exceptions on both: the calls of the
 * unwinder and libsupc++ that use the OS's data go through the gate.
 */

#if USER_MODE

/* Offsets used by the assembly below. */
struct user_t
{
  uint32_t ksp;  /*  0: the OS stack, as it was when user mode was entered */
  uint32_t klim; /*  4: and its limit */
  uint32_t usp;  /*  8: the app's stack, during a system call */
  uint32_t ulim; /* 12: and its limit */
  uint32_t lr;   /* 16: where the system call returns to */
  uint32_t op;   /* 20: which one: an index into unix_api_t, or kUserOp* */
  thread*  th;
  uint32_t top;                  /* where its stack starts: below what user_prepare put there */
  uint32_t ctl, plim;            /* of the thread while it does not run */
  uint32_t lo[kUserRegions], hi[kUserRegions]; /* its memory: [lo, hi) */
  uint32_t err;                  /* address of its errno, in its stack block */
  uint32_t eh;                   /* its C++ exception state (3 words), there too */
  uint32_t slo, shi;             /* its own stack: [slo, shi) */
  uint32_t call;                 /* the µOS++ function it called (kUserOpUos) */
  uint32_t tfn, targ;            /* a µOS++ thread's function and argument */
  uint32_t slock;                /* scheduler::lock () as seen by the thread */
  uint32_t ua[4];                /* RISC-V: a4-a7 of a call into µOS++ */
};
static_assert (offsetof (user_t, op) == 20u);

constexpr uint32_t kUserOpRet   = 0x100u; /* the function user_enter called is done */
constexpr uint32_t kUserOpErrno = 0x101u;
constexpr uint32_t kUserOpUos   = 0x300u; /* a call into µOS++ (tlb_port_user_call) */
constexpr uint32_t kUserApiN    = sizeof (unix_api_t) / 4u;

static user_t* volatile s_user_cur[2]; /* the user-mode process each core runs */

/* The state of thread k of p in user mode (th[k]); null: none. */
static user_t*
user_of (const proc_slot_t* p, unsigned k)
{
  return k == 0u ? p->user : k == 1u ? p->user2 : p->uu[k];
}

#if ELF_NATIVE_RT
/* Is a one of µOS++'s objects (g_uos_data), [a, a + n) inside it? */
static bool
uos_data_at (uint32_t a, uint32_t n)
{
  for (uint32_t i = 0u; i < g_uos_data_count; ++i)
    if (a - g_uos_data[2u * i] < g_uos_data[2u * i + 1u]
        && a + n <= g_uos_data[2u * i] + g_uos_data[2u * i + 1u])
      return true;
  return false;
}

namespace __cxxabiv1
{
  extern void (*__unexpected_handler) (); /* libsupc++ */
}
#if ROOT_RV
extern "C" const char __user_os_data_start[], __user_os_data_end[]; /* unix_rv.ld */
#endif

/* The OS's data code in user mode may use, [va, va + n): µOS++'s objects
 * (sysclock, memory::default_resource) and the memory resource's µOS++
 * part may be read, and its counters (inline memory_resource::allocate)
 * written; never its vtable pointer or what follows (os_res). libsupc++'s
 * terminate and unexpected handlers may be read (a throw stores them in
 * the exception); on RISC-V the unwinder's data too (its table of register
 * sizes, filled at boot: os_eh_frames_init). */
static bool
user_os_data (uint32_t va, uint32_t n, bool write)
{
  const uint32_t res = va - static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&s_app_uos_res));
  const bool     rd  = (res + n <= sizeof (os::rtos::memory::memory_resource) && res < res + n)
                  || va == reinterpret_cast<uintptr_t> (&__cxxabiv1::__terminate_handler)
                  || va == reinterpret_cast<uintptr_t> (&__cxxabiv1::__unexpected_handler);
  if (write)
    return rd && res >= 4u;
#if ROOT_RV
  const uint32_t lo = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (__user_os_data_start));
  if (va - lo < static_cast<uint32_t> (__user_os_data_end - __user_os_data_start)
      && va + n <= static_cast<uint32_t> (reinterpret_cast<uintptr_t> (__user_os_data_end)))
    return true;
#endif
  return rd || uos_data_at (va, n);
}
#endif

#if !ROOT_RV
static bool
user_unpriv (void)
{
  uint32_t c;
  __asm__ volatile ("mrs %0, control" : "=r"(c));
  return (c & 1u) != 0u;
}

/* The MPU regions of a process: 0 and 1 are the window's trap; 2 the flash,
 * 3.. its blocks. In a handler or with interrupts off. They may stay when
 * another thread runs: the OS and the other apps are privileged, and may
 * use this memory anyway. */
static void
user_mpu_load (const user_t* u)
{
  auto& rnr  = rp2350::reg (0xE000ED98u);
  auto& rbar = rp2350::reg (0xE000ED9Cu);
  auto& rlar = rp2350::reg (0xE000EDA0u);
  rp2350::reg (0xE000EDC0u) = (rp2350::reg (0xE000EDC0u) & ~0xFF00u) | 0xFF00u; /* attribute 1: normal, cached */
  for (uint32_t i = 0u; i < kUserRegions; ++i)
    {
      rnr  = 3u + i;
      rlar = 0u;
    }
  rnr  = 2u;
  rbar = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (__uos_gated_end)) | (3u << 1); /* read only, for all */
  rlar = ((kFlashBase + 0x00FFFFE0u) & ~31u) | (1u << 1) | 1u; /* attribute 1, on */
  for (uint32_t i = 0u; i < kUserRegions; ++i)
    if (u->hi[i] > u->lo[i])
      {
        rnr  = 3u + i;
        rbar = u->lo[i] | (1u << 1) | 1u; /* read, write, for all; no execution */
        rlar = ((u->hi[i] - 1u) & ~31u) | (1u << 1) | 1u;
      }
  __asm__ volatile ("dsb\n\tisb" ::: "memory");
}

/* A MemManage fault in user mode: a region its other thread added (the heap
 * grew) may be missing here; then load them and run it again. */
extern "C" int
tlb_port_user_access (uint32_t va, uint32_t, bool)
{
  const user_t* const u = s_user_cur[port_cpu_id () & 1u];
  if (u == nullptr || !user_unpriv ())
    return 0;
  for (uint32_t i = 0u; i < kUserRegions; ++i)
    if (va >= u->lo[i] && va < u->hi[i])
      {
        rp2350::reg (0xE000ED98u) = 3u + i;
        if ((rp2350::reg (0xE000ED9Cu) & ~31u) == u->lo[i] && (rp2350::reg (0xE000EDA0u) & 1u) != 0u)
          return 1;
        user_mpu_load (u);
        return 2;
      }
  return 0;
}

#if ELF_NATIVE_RT
extern "C" bool
tlb_port_user_mem (uint32_t va, uint32_t size, bool write, uint32_t* v)
{
  const uint32_t n = size ? size : 1u;
  if (s_user_cur[port_cpu_id () & 1u] == nullptr || !user_unpriv () || !user_os_data (va, n, write))
    return false;
  if (v == nullptr)
    return true;
  volatile void* const a = reinterpret_cast<volatile void*> (static_cast<uintptr_t> (va));
  if (write)
    {
      if (n == 1u)
        *static_cast<volatile uint8_t*> (a) = static_cast<uint8_t> (*v);
      else if (n == 2u)
        *static_cast<volatile uint16_t*> (a) = static_cast<uint16_t> (*v);
      else
        *static_cast<volatile uint32_t*> (a) = *v;
    }
  else
    *v = n == 1u   ? *static_cast<volatile uint8_t*> (a)
         : n == 2u ? *static_cast<volatile uint16_t*> (a)
                   : *static_cast<volatile uint32_t*> (a);
  return true;
}

extern "C" void user_gate_ok (void);

/* Code in user mode ran into µOS++'s code (an import, a virtual call):
 * if that is where a function starts, the frame now goes to user_gate_ok
 * with privilege, as after the svc, and user_dispatch makes the call. */
extern "C" bool
tlb_port_user_call (uint32_t* frame)
{
  user_t* const u = s_user_cur[port_cpu_id () & 1u];
  if (u == nullptr || !user_unpriv () || !uos_gate_entry (frame[6]))
    return false;
  u->op    = kUserOpUos;
  u->call  = frame[6] | 1u;
  frame[4] = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (u));
  frame[6] = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (user_gate_ok)) & ~1u;
  __asm__ volatile ("mrs r3, control\n\tbic r3, r3, #1\n\tmsr control, r3\n\tisb" ::: "r3", "memory");
  return true;
}
#endif /* ELF_NATIVE_RT */

/* From the kernel's hook, for the thread picked to run (a handler, the
 * kernel locked): the core's registers are still those of the one before. */
extern "C" bool
tlb_port_switch_in (void* th, uint32_t lim)
{
  const unsigned cpu = port_cpu_id () & 1u;
  uint32_t       ctl;
  __asm__ volatile ("mrs %0, control" : "=r"(ctl));
  if (user_t* const old = s_user_cur[cpu])
    {
      uint32_t plim;
      __asm__ volatile ("mrs %0, psplim" : "=r"(plim));
      old->ctl        = ctl & 1u;
      old->plim       = plim;
      s_user_cur[cpu] = nullptr;
    }
  else if (g_user_procs == 0u)
    return false;
  user_t* u = nullptr;
  for (unsigned i = 0u; g_user_procs != 0u && i < kMaxProcSlots; ++i)
    for (unsigned k = 0u; k < kMaxThreadsPerProc; ++k)
      if (user_t* const v = user_of (proc_at (i), k); v != nullptr && v->th == th)
        u = v;
  s_user_cur[cpu] = u;
  if (u != nullptr)
    {
      user_mpu_load (u);
      lim = u->plim;
    }
  ctl = (ctl & ~1u) | (u ? u->ctl : 0u);
  __asm__ volatile ("msr psplim, %0\n\tmsr control, %1\n\tisb" ::"r"(lim), "r"(ctl) : "memory");
  return true;
}

#else
#include <port_ctx.hpp> /* PORT_CTX_SIZE: a trap frame */

/* RISC-V. In a trap: was it taken in U-mode? */
static bool
user_unpriv (void)
{
  uint32_t m;
  __asm__ volatile ("csrr %0, mstatus" : "=r"(m));
  return (m & (3u << 11)) == 0u;
}

/* PMP entries 2..5 of this hart are a small TLB of the app's blocks: an
 * entry is a power of two, a block is not, so a fault loads the largest
 * piece of the block that holds the address (tlb_port_user_access). A piece
 * in PSRAM is read only: PSRAM has no exclusive access, so a hardware AMO
 * there never ends (Hazard3 retries its write for ever); its stores and AMOs
 * fault and the trap does them (code 3). The others: tlb_pmp_rv.c. */
constexpr unsigned kPmpUser = 4u;
static uint32_t    s_pmp_addr[2][kPmpUser]; /* what the entries hold; 0: off */
static uint8_t     s_pmp_next[2];

static void
pmp_set (unsigned i, uint32_t addr, bool ro = false)
{
  const uint32_t cfg = addr != 0u ? (ro ? 0x1Cu : 0x1Eu) : 0u; /* NAPOT, read (, write): Hazard3's order (RP2350-E6) */
  switch (i)
    {
#define PMP_ONE(n, a, c, sh)                                                             \
  case n:                                                                                \
    __asm__ volatile ("csrc " c ", %0\n\tcsrw " a ", %1\n\tcsrs " c ", %2"               \
                      ::"r"(0xFFu << sh), "r"(addr), "r"(cfg << sh) : "memory");         \
    break;
      PMP_ONE (0, "pmpaddr2", "pmpcfg0", 16)
      PMP_ONE (1, "pmpaddr3", "pmpcfg0", 24)
      PMP_ONE (2, "pmpaddr4", "pmpcfg1", 0)
      PMP_ONE (3, "pmpaddr5", "pmpcfg1", 8)
#undef PMP_ONE
    }
}

/* This hart now runs u: none of the pieces of the one before. */
static void
user_mpu_load (const user_t*)
{
  const unsigned h = port_cpu_id () & 1u;
  for (unsigned i = 0u; i < kPmpUser; ++i)
    if (s_pmp_addr[h][i] != 0u)
      {
        s_pmp_addr[h][i] = 0u;
        pmp_set (i, 0u);
      }
}

static bool user_mem_ok (const user_t* u, uint32_t a, uint32_t last, bool write);

/* The stack guard of a thread in U-mode (no stack limit register): the 64
 * bytes from the first 32-byte boundary of its stack, which no PMP entry
 * covers, so that an overflow faults there. A frame of more than about 64
 * bytes may jump over them: its sp below them is then seen at its next fault
 * or switch-out (app_end.hpp), and ends it. */
constexpr uint32_t kGuardBytes = 64u;

static uint32_t
user_guard (const user_t* u)
{
  return (u->slo + 31u) & ~31u;
}

/* Its sp below this: a stack overflow (app_end.hpp). */
static uint32_t
user_floor (const user_t* u)
{
  return user_guard (u) + kGuardBytes;
}

/* In a trap from U-mode, an access outside the window (tlb_emulate_rv.c). */
extern "C" int
tlb_port_user_access (uint32_t va, uint32_t size, bool write)
{
  const unsigned      h = port_cpu_id () & 1u;
  const user_t* const u = s_user_cur[h];
#if ELF_NATIVE_RT
  /* µOS++'s in_handler_mode () reads the trap nesting: the app's thread is
   * in none, this trap is the OS's. */
  const uint32_t tn = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (riscv_trap_nesting));
  if (u != nullptr && !write && va - tn < 8u && va + size <= tn + 8u)
    return 4;
  if (u != nullptr && va + size >= va && user_os_data (va, size, write))
    return 3;
#endif
  if (u == nullptr || va + size < va || !user_mem_ok (u, va, va + size - 1u, write))
    return 0;
  const uint32_t g = user_guard (u);
  if (va + size > g && va < g + kGuardBytes)
    return 0;
  for (uint32_t i = 0u; i < kUserRegions; ++i)
    if (va >= u->lo[i] && va < u->hi[i])
      {
        uint32_t len = 32u;
        for (;;)
          {
            const uint32_t b = va & ~(2u * len - 1u);
            if (b < u->lo[i] || b + 2u * len > u->hi[i] || (b < g + kGuardBytes && b + 2u * len > g))
              break;
            len *= 2u;
          }
        const uint32_t addr = ((va & ~(len - 1u)) >> 2) | ((len >> 3) - 1u);
        const bool     ps   = va - 0x11000000u < 0x01000000u;
        for (unsigned k = 0u; k < kPmpUser; ++k)
          if (s_pmp_addr[h][k] == addr)
            return write && ps ? 3 : 1; /* it is there: a write to its PSRAM; misaligned, or the bus */
        const unsigned k = s_pmp_next[h];
        s_pmp_next[h]    = static_cast<uint8_t> ((k + 1u) % kPmpUser);
        s_pmp_addr[h][k] = addr;
        pmp_set (k, addr, ps);
        return 2;
      }
  return 1;
}

/* A stack guard for every thread of a native app in M-mode (one in U-mode
 * has PMP entries of its own, user_guard): entry 2, the first piece's,
 * refuses even M-mode (PMPCFGM0) the 64 bytes at the bottom of the running
 * thread's stack, so an overflow faults at once. Below them is where its
 * trap frames go (trap.S), not on the stack that overflowed; below that,
 * µOS++'s magic word. A frame of more than about 200 bytes may still jump
 * over them. */
static uint32_t    s_guard[2];   /* what entry 2 refuses on each hart; 0: none */
static uint32_t    s_guard_hits; /* faults there (the self-test) */

static uint32_t
guard_of (uint32_t lo)
{
  return (lo + 4u + PORT_CTX_SIZE + kGuardBytes - 1u) & ~(kGuardBytes - 1u);
}

static uint32_t
guard_at (thread* t)
{
  return guard_of (static_cast<uint32_t> (reinterpret_cast<uintptr_t> (t->stack ().bottom ())));
}

static void
guard_set (unsigned h, uint32_t g)
{
  if (g == 0u && s_guard[h] == 0u)
    return;
  s_guard[h]       = g;
  s_pmp_addr[h][0] = 0u;
  if (g != 0u)
    __asm__ volatile ("csrc pmpcfg0, %0\n\tcsrw pmpaddr2, %1\n\tcsrs pmpcfg0, %2\n\tcsrsi 0xbd0, 4"
                      ::"r"(0xFFu << 16), "r"((g >> 2) | (kGuardBytes / 8u - 1u)), "r"(0x18u << 16)
                      : "memory");
  else
    __asm__ volatile ("csrci 0xbd0, 4\n\tcsrc pmpcfg0, %0" ::"r"(0xFFu << 16) : "memory");
}

/* From the kernel's switch, in the trap, the kernel locked: th runs next,
 * from frame. */
extern "C" void*
riscv_port_switch_in_hook (thread* th, void* frame)
{
  const unsigned h = port_cpu_id () & 1u;
  user_t*        u = nullptr;
  uint32_t       g = 0u;
  /* By its stack: th[] is set only after the thread may have started. */
  const uint32_t b = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (th->stack ().bottom ()));
  auto           on = [b] (const uint8_t* s) { return b - static_cast<uint32_t> (reinterpret_cast<uintptr_t> (s)) < 16u; };
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    {
      proc_slot_t* const p = proc_at (i);
      if (!p->active || p->is_guest)
        continue;
      bool mine = false;
      for (unsigned k = 0u; k < kMaxThreadsPerProc; ++k)
        if (user_t* const v = user_of (p, k); v != nullptr && v->th == th)
          u = v, mine = true;
      if (!mine && (on (p->stack_lo) || on (p->tstack)))
        g = guard_at (th);
    }
  if (g != 0u && frame != reinterpret_cast<void*> (g - PORT_CTX_SIZE))
    frame = std::memmove (reinterpret_cast<void*> (g - PORT_CTX_SIZE), frame, PORT_CTX_SIZE);
  guard_set (h, g);
  if (u != nullptr && u != s_user_cur[h])
    user_mpu_load (u);
  s_user_cur[h] = u;
  return frame;
}

#endif

/* Bytes at the bottom of the stack of an app in M-mode it cannot use: on
 * RISC-V, its trap frame area and the guard. */
static uint32_t
stack_skip (const uint8_t* lo)
{
#if ROOT_RV
  const uint32_t a = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (lo));
  return lo != nullptr ? guard_of (a) + kGuardBytes - a : 0u;
#else
  (void)lo;
  return 0u;
#endif
}

/* Is sp in the stack block of the app this core runs in user mode? */
static bool
user_on_stack (const void* sp)
{
  const user_t* const u = s_user_cur[port_cpu_id () & 1u];
  const uint32_t      a = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (sp));
  return u != nullptr && a >= u->slo && a < u->shi;
}

#if !ROOT_RV
/* The running thread (of the caller's core) goes to the OS's side: it ends.
 * In a handler. `lim`: the limit for the stack it goes on with. */
static void
user_leave (uint32_t lim)
{
  if (s_user_cur[port_cpu_id () & 1u] == nullptr)
    return;
  __asm__ volatile ("mrs r3, control\n\tbic r3, r3, #1\n\tmsr control, r3\n\tmsr psplim, %0\n\tisb"
                    ::"r"(lim) : "r3", "memory");
}

#endif

#if !ROOT_RV
extern "C" void     user_gate_ok (void);
extern "C" uint32_t fault_common (uint32_t* frame, const char* which, uint32_t exc_return); /* rp2350_uos_smp.cpp */
#endif
static bool         user_str (proc_slot_t* p, const char* s);                              /* app_files.hpp */
static bool         user_str_ok (proc_slot_t* p, uint32_t a);
static bool         user_buf (proc_slot_t* p, const volatile void* b, uint32_t len, bool write);
static void         user_bad (proc_slot_t* p, uint32_t a);                                /* app_files.hpp */

#if !ROOT_RV
/* An svc: from the gate, the thread goes on after it with privilege, and
 * with its user_t in r12. From anywhere else it is an illegal instruction. */
extern "C" uint32_t
user_svc (uint32_t* frame, uint32_t exc_return)
{
  user_t* const u = s_user_cur[port_cpu_id () & 1u];
  if (u != nullptr && (exc_return & 0xCu) == 0xCu && user_unpriv ()
      && frame[6] == (static_cast<uint32_t> (reinterpret_cast<uintptr_t> (user_gate_ok)) & ~1u))
    {
      u->op    = frame[4];
      frame[4] = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (u));
      __asm__ volatile ("mrs r3, control\n\tbic r3, r3, #1\n\tmsr control, r3\n\tisb" ::: "r3", "memory");
      return exc_return;
    }
  return fault_common (frame, "an svc instruction", exc_return);
}

extern "C" __attribute__ ((naked)) void
SVC_Handler (void)
{
  __asm__ volatile ("tst lr, #4\n\t"
                    "ite eq\n\t"
                    "mrseq r0, msp\n\t"
                    "mrsne r0, psp\n\t"
                    "mov r1, lr\n\t"
                    "bl user_svc\n\t"
                    "bx r0\n\t");
}

#else
extern "C" void user_sys (void);
extern "C" void user_ret (void);

/* From a trap in U-mode to the OS: the trap returns to `to`, in M-mode, on
 * the thread's OS stack; from there on it is a call like any, which comes
 * back to lr in U-mode (user_sys). */
static void
user_to_os (uint32_t* x, user_t* u, uint32_t lr, void (*to) (void))
{
  u->usp = x[2];
  u->lr  = lr;
  x[14]  = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (u));
  x[2]   = u->ksp;
  __asm__ volatile ("mv %0, gp" : "=r"(x[3])); /* the OS's: the app may have changed its own */
  x[4] = 0u;
  x[0]   = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (to));
  x[32] |= 3u << 11;
}

/* An ecall in U-mode, from anywhere. */
extern "C" bool
tlb_port_user_ecall (uint32_t* x)
{
  user_t* const u = s_user_cur[port_cpu_id () & 1u];
  if (u == nullptr)
    return false;
  u->op = x[17];
  user_to_os (x, u, x[0] + 4u, u->op == kUserOpRet ? user_ret : user_sys);
  return true;
}

#if ELF_NATIVE_RT
/* Code in U-mode ran into µOS++'s code (an import, a virtual call), which
 * the PMP does not let it run (tlb_pmp_rv.c): if that is where a function
 * starts, user_dispatch makes the call (a0-a7), which returns to ra. */
extern "C" bool
tlb_port_user_call (uint32_t* x)
{
  user_t* const u = s_user_cur[port_cpu_id () & 1u];
  if (u == nullptr || !uos_gate_entry (x[0]))
    return false;
  u->op   = kUserOpUos;
  u->call = x[0];
  for (uint32_t i = 0u; i < 4u; ++i)
    u->ua[i] = x[14u + i];
  user_to_os (x, u, x[1], user_sys);
  return true;
}
#endif

/* An instruction of M-mode that µOS++'s inline code runs in the app:
 * interrupts::critical_section (csrrci / csrrsi mstatus, MIE) does nothing,
 * as a cpsid without privilege on ARM, and reads MIE set; this_hart ()
 * (csrr mhartid) reads the hart. Anything else (a read of mstatus too)
 * ends the app. */
extern "C" bool
tlb_port_user_csr (uint32_t* x)
{
  if (s_user_cur[port_cpu_id () & 1u] == nullptr)
    return false;
  const uint32_t pc  = x[0];
  const uint32_t in  = *reinterpret_cast<const volatile uint16_t*> (pc)
                      | static_cast<uint32_t> (*reinterpret_cast<const volatile uint16_t*> (pc + 2u)) << 16;
  const uint32_t f3  = (in >> 12) & 7u, rd = (in >> 7) & 31u, rs = (in >> 15) & 31u, csr = in >> 20;
  uint32_t       v   = 0u;
  if ((in & 0x7Fu) != 0x73u)
    return false;
  if (csr == 0xF14u && f3 == 2u && rs == 0u)
    v = port_cpu_id ();
  else if (csr == 0x300u && f3 >= 6u && rs == 8u)
    v = 8u;
  else
    return false;
  if (rd != 0u)
    x[rd] = v;
  x[0] = pc + 4u;
  return true;
}

#endif

#if ELF_NATIVE_RT
/* A call into µOS++ (tlb_port_user_call): at most 8 arguments, ARM r0-r3
 * and 4 words of its stack, RISC-V a0-a7; the result in r0-r1 / a0-a1.
 * The arguments are not checked (how many a function takes is not known
 * here): this stops mistakes (a jump into the OS, a timer), not an attack. */
static uint64_t
user_uos_call (uint32_t a, uint32_t b, uint32_t c, uint32_t d, user_t* u, proc_slot_t* p)
{
#if ROOT_RV
  const uint32_t* const s = u->ua;
#else
  uint32_t s[4] = {};
  for (uint32_t i = 0u; i < 4u; ++i)
    if (const uint32_t w = u->usp + 4u * i; user_mem_ok (u, w, w + 3u, false))
      s[i] = *reinterpret_cast<const uint32_t*> (static_cast<uintptr_t> (w));
#endif
  /* The scheduler lock (inline µOS++ code, e.g. memory_resource::allocate):
   * an app in user mode never holds the kernel's spinlock with interrupts
   * masked; it keeps the state only (what it calls inside locks itself). */
  if ((u->call & ~1u) == s_uos_lock[0] || (u->call & ~1u) == s_uos_lock[1])
    {
      const uint32_t was = u->slock;
      u->slock           = (u->call & ~1u) == s_uos_lock[0] ? 1u : (a & 1u);
      return was;
    }
  if (uos_refused (u->call))
    {
      shprintf ("\n[%s] µOS++ timers are not available in user mode (their functions run in an interrupt)\n",
                p->name);
      user_bad (p, u->call);
      return 0u;
    }
  using fn8 = uint64_t (*) (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
  return reinterpret_cast<fn8> (u->call) (a, b, c, d, s[0], s[1], s[2], s[3]);
}
#endif

/* A system call, on the OS's stack, privileged. What the app passes is
 * checked by the calls themselves (user_buf, user_str). */
extern "C" uint64_t
user_dispatch (uint32_t a, uint32_t b, uint32_t c, uint32_t d, user_t* u)
{
  using fn4        = uint32_t (*) (uint32_t, uint32_t, uint32_t, uint32_t);
  const uint32_t n = u->op;
  if (n == kUserOpErrno)
    return u->err;
  proc_slot_t* const p  = current_proc ();
  auto               at = [] (uint32_t x) { return reinterpret_cast<void*> (static_cast<uintptr_t> (x)); };
#if ELF_NATIVE_RT
  if (n == kUserOpUos)
    return user_uos_call (a, b, c, d, u, p);
#endif
  if (n - kUserOpGated < kUserGatedN)
    {
      /* The pointers these exports look at; strings of a failed assert
       * that are not its own are not printed. */
      const uint32_t g  = n - kUserOpGated;
      bool           ok = true;
      if (g == kUg_app_free || g == kUg_app_delete || g == kUg_app_delete_sized || g == kUg_app_realloc)
        ok = a == 0u || user_buf (p, at (a), 1u, true);
      else if (g == kUg_app_guard_acquire || g == kUg_app_guard_release || g == kUg_app_guard_abort)
        ok = (a & 3u) == 0u && user_buf (p, at (a), 4u, true);
      else if (g == kUg_app_assert_func)
        {
          for (uint32_t* s : { &a, &c, &d })
            if (*s != 0u && !user_str_ok (p, *s))
              *s = 0u;
        }
      else if (g == kUg_os_cxa_get_globals)
        return u->eh; /* its own, in its stack block */
      else if (g == kUg_os_cxa_free_exception)
        ok = user_buf (p, at (a - sizeof (app_cxa_header_t)), 1u, true);
#if ROOT_RV
      else if (g == kUg_eh_find_fde)
        ok = user_buf (p, at (b), 12u, true); /* dwarf_eh_bases: 3 pointers */
      else if (g == kUg_app_register_frame_info || g == kUg_app_deregister_frame_info)
        ok = user_buf (p, at (a), 4u, false) && (g == kUg_app_deregister_frame_info || user_buf (p, at (b), 24u, true));
#else
      else if (g == kUg___real___gnu_Unwind_Find_exidx)
        ok = user_buf (p, at (b), 4u, true);
#endif
      if (!ok)
        return 0u;
      return reinterpret_cast<fn4> (s_user_gated[g]) (a, b, c, d);
    }
  if (n >= kUserApiN)
    return static_cast<uint32_t> (-1);
  /* The calls that do not look at their pointers. */
  auto is = [n] (size_t off) { return n == off / 4u; };
  bool ok = true;
  if (is (offsetof (unix_api_t, atomic_add)))
    ok = (a & 3u) == 0u && user_buf (p, at (a), 4u, true);
  else if (is (offsetof (unix_api_t, vread)))
    ok = user_buf (p, at (b), c, true);
  else if (is (offsetof (unix_api_t, vwrite)))
    ok = user_buf (p, at (b), c, false);
  else if (is (offsetof (unix_api_t, flash_map)) || is (offsetof (unix_api_t, flash_mmap))
           || is (offsetof (unix_api_t, flash_mmap_rw)))
    ok = user_str (p, static_cast<const char*> (at (a))) && (b == 0u || user_buf (p, at (b), 4u, true));
  if (!ok)
    return static_cast<uint32_t> (-1);
  return reinterpret_cast<fn4> (reinterpret_cast<const uint32_t*> (&g_unix_api)[n]) (a, b, c, d);
}

#if !ROOT_RV
/* user_gate: r0-r3 the arguments, r12 the operation. The app may jump to
 * any instruction of it, or of the OS: without privilege that gives it
 * nothing. user_gate_ok is reached with privilege only through the svc.
 *
 * user_enter (u, fn, a0, a1): calls fn (a0, a1) in user mode and returns
 * what it returns: fn comes back to user_done, whose svc finds in u->ksp
 * the registers pushed here. PSPLIM is 0 while the stacks change. */
__asm__ (
    ".syntax unified\n"
    ".section .text.user_gate, \"ax\"\n"
    ".thumb\n"
    ".align 2\n"
    ".thumb_func\n.type user_done, %function\n"
    "user_done:\n"
    "  movw  r12, #0x100\n"
    ".thumb_func\n.type user_gate, %function\n"
    "user_gate:\n"
    "  svc   #0x55\n"
    ".global user_gate_ok\n.thumb_func\n.type user_gate_ok, %function\n"
    "user_gate_ok:\n"
    "  str   lr, [r12, #16]\n"
    "  mov   lr, sp\n"
    "  str   lr, [r12, #8]\n"
    "  mov   lr, #0\n"
    "  msr   psplim, lr\n"
    "  ldr   lr, [r12, #0]\n"
    "  mov   sp, lr\n"
    "  ldr   lr, [r12, #4]\n"
    "  msr   psplim, lr\n"
    "  ldr   lr, [r12, #20]\n"
    "  cmp   lr, #0x100\n"
    "  beq   1f\n"
    "  push  {r4, r5}\n"
    "  mov   r4, r12\n"
    "  push  {r4, r5}\n" /* the fifth argument: u */
    "  bl    user_dispatch\n"
    "  mov   r12, r4\n"
    "  add   sp, sp, #8\n"
    "  pop   {r4, r5}\n"
    "  mov   r3, #0\n"
    "  msr   psplim, r3\n"
    "  ldr   r3, [r12, #8]\n"
    "  mov   sp, r3\n"
    "  ldr   r3, [r12, #12]\n"
    "  msr   psplim, r3\n"
    "  ldr   lr, [r12, #16]\n"
    "  mrs   r3, control\n"
    "  orr   r3, r3, #1\n"
    "  msr   control, r3\n"
    "  isb\n"
    "  mov   r2, #0\n"
    "  mov   r3, #0\n"
    "  mov   r12, #0\n"
    "  bx    lr\n"
    "1:\n"
    "  vpop  {s16-s31}\n"
    "  pop   {r3-r11, pc}\n"
    ".global user_enter\n.thumb_func\n.type user_enter, %function\n"
    "user_enter:\n"
    "  push  {r3-r11, lr}\n"
    "  vpush {s16-s31}\n"
    "  mov   r4, sp\n"
    "  str   r4, [r0, #0]\n"
    "  mov   r12, r1\n"
    "  mov   r4, #0\n"
    "  msr   psplim, r4\n"
    "  ldr   r4, [r0, #8]\n"
    "  mov   sp, r4\n"
    "  ldr   r4, [r0, #12]\n"
    "  msr   psplim, r4\n"
    "  adr   lr, user_done\n"
    "  orr   lr, lr, #1\n"
    "  mov   r0, r2\n"
    "  mov   r1, r3\n"
    "  mrs   r4, control\n"
    "  orr   r4, r4, #1\n"
    "  msr   control, r4\n"
    "  isb\n"
    "  mov   r2, #0\n"
    "  mov   r3, #0\n"
    "  mov   r4, #0\n"
    "  bx    r12\n"
    ".previous\n");

#else
/* user_sys: a0-a3 the arguments, a4 = u; sp is u->ksp. The callee-saved
 * registers and ra are the app's and come back as they were.
 *
 * user_enter (u, fn, a0, a1): calls fn (a0, a1) in U-mode and returns what
 * it returns: fn comes back to user_done, whose ecall goes to user_ret with
 * sp = u->ksp, where the registers were saved. While the hart is in U-mode
 * mscratch is u->ksp: a trap puts its frame below it (trap.S). */
__asm__ (
    ".section .text.user_gate, \"ax\"\n"
    ".align 2\n"
    "user_done:\n"
    "  li    a7, 0x100\n"
    "  ecall\n"
    ".global user_sys\n.type user_sys, @function\n"
    "user_sys:\n"
    "  addi  sp, sp, -16\n"
    "  sw    a4, 0(sp)\n"
    "  sw    ra, 4(sp)\n" /* the app's: its stub returns with it */
    "  call  user_dispatch\n"
    "  lw    a4, 0(sp)\n"
    "  lw    ra, 4(sp)\n"
    "  addi  sp, sp, 16\n"
    "  csrci mstatus, 8\n"
    "  lw    t0, 16(a4)\n"
    "  csrw  mepc, t0\n"
    "  csrw  mscratch, sp\n"
    "  li    t0, 0x1800\n"
    "  csrc  mstatus, t0\n"
    "  li    t0, 0x80\n"
    "  csrs  mstatus, t0\n"
    "  lw    sp, 8(a4)\n"
    "  lw    tp, 12(a4)\n"
    "2:\n"
    "  li    t0, 0\n  li t1, 0\n  li t2, 0\n  li t3, 0\n  li t4, 0\n  li t5, 0\n  li t6, 0\n"
    "  li    a2, 0\n  li a3, 0\n  li a4, 0\n  li a5, 0\n  li a6, 0\n  li a7, 0\n"
    "  mret\n"
    ".global user_ret\n.type user_ret, @function\n"
    "user_ret:\n"
    "  lw    ra, 0(sp)\n  lw s0, 4(sp)\n  lw s1, 8(sp)\n  lw s2, 12(sp)\n  lw s3, 16(sp)\n"
    "  lw    s4, 20(sp)\n  lw s5, 24(sp)\n  lw s6, 28(sp)\n  lw s7, 32(sp)\n  lw s8, 36(sp)\n"
    "  lw    s9, 40(sp)\n  lw s10, 44(sp)\n  lw s11, 48(sp)\n  lw tp, 52(sp)\n"
    "  .option push\n  .option norelax\n  la gp, __global_pointer$\n  .option pop\n"
    "  addi  sp, sp, 64\n"
    "  ret\n"
    ".global user_enter\n.type user_enter, @function\n"
    "user_enter:\n"
    "  addi  sp, sp, -64\n"
    "  sw    ra, 0(sp)\n  sw s0, 4(sp)\n  sw s1, 8(sp)\n  sw s2, 12(sp)\n  sw s3, 16(sp)\n"
    "  sw    s4, 20(sp)\n  sw s5, 24(sp)\n  sw s6, 28(sp)\n  sw s7, 32(sp)\n  sw s8, 36(sp)\n"
    "  sw    s9, 40(sp)\n  sw s10, 44(sp)\n  sw s11, 48(sp)\n  sw tp, 52(sp)\n"
    "  csrci mstatus, 8\n"
    "  sw    sp, 0(a0)\n"
    "  csrw  mscratch, sp\n"
    "  csrw  mepc, a1\n"
    "  li    t0, 0x1800\n"
    "  csrc  mstatus, t0\n"
    "  li    t0, 0x80\n"
    "  csrs  mstatus, t0\n"
    "  lw    sp, 8(a0)\n"
    "  lw    tp, 12(a0)\n" /* ulim: the address of its errno */
    "  la    ra, user_done\n"
    "  mv    a0, a2\n"
    "  mv    a1, a3\n"
    "  li    s0, 0\n  li s1, 0\n  li s2, 0\n  li s3, 0\n  li s4, 0\n  li s5, 0\n"
    "  li    s6, 0\n  li s7, 0\n  li s8, 0\n  li s9, 0\n  li s10, 0\n  li s11, 0\n"
    "  j     2b\n"
    ".previous\n");

#endif

extern "C" uint32_t user_enter (user_t* u, uint32_t fn, uint32_t a0, uint32_t a1);

/* The table the app gets: one small function per call, in flash. */
template <uint32_t N>
__attribute__ ((naked)) static void
user_stub (void)
{
#if ROOT_RV
  __asm__ volatile ("li a7, %0\n\tecall\n\tret" ::"i"(N));
#else
  __asm__ volatile ("movw r12, %0\n\tb.w user_gate" ::"i"(N));
#endif
}

template <size_t... I>
constexpr std::array<void (*) (void), sizeof...(I)>
user_stubs (std::index_sequence<I...>)
{
  return { &user_stub<I>... };
}
static constexpr auto s_user_api = user_stubs (std::make_index_sequence<kUserApiN>{});

#if !ROOT_RV
/* libunix's errno (__errno): per thread, in the OS; for an app in user mode
 * a word of its own stack block. The app's code calls this directly. */
__attribute__ ((naked)) static int*
user_errno_call (void)
{
  __asm__ volatile ("movw r12, %0\n\tb.w user_gate" ::"i"(kUserOpErrno));
}

static int*
app_errno (void)
{
  return user_unpriv () ? user_errno_call () : __errno ();
}

#else
/* The same: which mode the code is in cannot be read in U-mode, but tp is 0
 * in every thread of the OS, and user_enter puts the address there. */
static int*
app_errno (void)
{
  int* e;
  __asm__ volatile ("mv %0, tp" : "=r"(e));
  return e != nullptr ? e : __errno ();
}
#endif

/* May the process use [a, last]? (write: for writing) */
static bool
user_mem_ok (const user_t* u, uint32_t a, uint32_t last, bool write)
{
  if (!write && a >= kFlashBase && last < kFlashBase + 0x01000000u)
    return true;
  for (uint32_t i = 0u; i < kUserRegions; ++i)
    if (a >= u->lo[i] && last < u->hi[i])
      return true;
  return false;
}

/* A block its heap grows by: one more region, if one is free. In the
 * gate, on the app's thread. */
static bool
user_region_add (proc_slot_t* p, const void* b, uint32_t len)
{
  const uint32_t lo = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (b));
  user_t* const  u  = p->user;
  if ((lo & 31u) != 0u)
    return false;
  for (uint32_t i = 0u; i < kUserRegions; ++i)
    if (u->hi[i] == 0u)
      {
        for (unsigned k = 0u; k < kMaxThreadsPerProc; ++k) /* its threads have the same memory */
          if (user_t* const v = user_of (p, k); v != nullptr)
            {
              v->lo[i] = lo;
              v->hi[i] = (lo + len + 31u) & ~31u;
#if !ROOT_RV
              if (s_user_cur[port_cpu_id () & 1u] == v)
                user_mpu_load (v);
#endif
            }
        return true;
      }
  return false;
}

static void
user_region_drop (proc_slot_t* p, const void* b)
{
  const uint32_t lo = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (b));
  for (unsigned k = 0u; k < kMaxThreadsPerProc; ++k)
    {
      user_t* const v = user_of (p, k);
      for (uint32_t i = 0u; v != nullptr && i < kUserRegions; ++i)
        if (v->hi[i] != 0u && v->lo[i] == lo)
          {
            v->lo[i] = v->hi[i] = 0u;
            if (s_user_cur[port_cpu_id () & 1u] == v)
              user_mpu_load (v);
          }
    }
}

/* Of the `room` bytes at a, those before the end of its block (a string). */
static uint32_t
user_mem_room (const user_t* u, uint32_t a, uint32_t room)
{
  for (uint32_t i = 0u; i < kUserRegions; ++i)
    if (a >= u->lo[i] && a < u->hi[i] && u->hi[i] - a < room)
      return u->hi[i] - a;
  return room;
}

/* proc_launch, before the thread is made: the OS stack, the regions, and
 * what the app reads at the top of its stack: the command line, errno. */
static bool
user_prepare (proc_slot_t* p)
{
  static_assert (sizeof (user_t) % 4u == 0u);
  struct top_t
  {
    unix_args_t args;
    int         err;
    uint32_t    eh[3]; /* __cxa_get_globals */
  };
  p->kstack = pool_take (kUserStackBytes);
  p->user   = reinterpret_cast<user_t*> (blk_alloc (pool (), sizeof (user_t)));
  if (p->kstack == nullptr || p->user == nullptr || p->stack_sz < 512u)
    return false;
  user_t* const u = p->user;
  std::memset (u, 0, sizeof *u);
  unsigned n   = 0u;
  auto     add = [&] (const volatile void* b, uint32_t len) {
    const uint32_t lo = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (b));
    if (b == nullptr || len == 0u)
      return true;
    if (n >= kUserRegions || (lo & 31u) != 0u)
      return false;
    u->lo[n]   = lo;
    u->hi[n++] = (lo + len + 31u) & ~31u;
    return true;
  };
  /* A block of its own is a multiple of 32 bytes: rounding up stays in it. */
  if (!add (p->stack_lo, p->stack_sz) || !add (p->blk, p->blk_len)
      || !add (p->globals_blk, p->globals_len)
      || !add (p->lib_win >= 0 ? proc_lib_window_ensure (p) : nullptr, kLibWindow))
    return false;

  memstat_fill (p->stack_lo, p->stack_sz);
  const uint32_t top = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p->stack_lo)) + p->stack_sz;
  top_t* const   t   = reinterpret_cast<top_t*> ((top - sizeof (top_t)) & ~15u);
  t->args            = p->args;
  for (uint32_t i = 0u; i < p->args.argc; ++i)
    t->args.argv[i] = t->args.str + (p->args.argv[i] - p->args.str);
  t->err  = 0;
  std::memset (t->eh, 0, sizeof t->eh);
  u->err  = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&t->err));
  u->eh   = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (t->eh));
  u->slo  = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p->stack_lo));
  u->shi  = u->slo + p->stack_sz;
  p->arg  = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&t->args));
  u->top  = p->arg;
#if ROOT_RV
  /* No stack limit register: 32 bytes at the bottom that are not its own. */
  u->lo[0] += 32u;
  u->ulim = u->err;
#else
  /* A switch saves up to 100 bytes (r4-r11, s16-s31) below the frame, with
   * privilege: they must fit above the bottom of the block. */
  u->ulim = (static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p->stack_lo)) + 4u + 100u + 7u) & ~7u;
  u->klim = (static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p->kstack)) + 4u + 7u) & ~7u;
  u->plim = u->klim;
#endif
  if (p->lib_hdr != nullptr)
    p->lib_hdr->sys = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&s_user_api));
  if (p->unix_sys != nullptr)
    *p->unix_sys = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&s_user_api));
  return true;
}

/* The app's thread, first: from here the switches know it. */
static void
user_begin (proc_slot_t* p)
{
  scheduler::kernel_critical_section scs;
  p->user->th                        = &this_thread::thread ();
  g_user_procs                       = g_user_procs + 1u;
  s_user_cur[port_cpu_id () & 1u]    = p->user;
  user_mpu_load (p->user);
}

/* The state of another thread of p in user mode (the regions of the
 * first): stack [stk, stk + sz) its own, kstk its OS stack. */
static void
user_state (proc_slot_t* p, user_t* v, uint8_t* stk, uint32_t sz, const uint8_t* kstk)
{
  const auto     a   = [] (const void* x) { return static_cast<uint32_t> (reinterpret_cast<uintptr_t> (x)); };
  const uint32_t top = (a (stk) + sz) & ~15u;
  *v                 = *p->user;
  v->th              = nullptr;
  v->ctl             = 0u;
  v->slock           = 0u;
  v->slo             = a (stk);
  v->shi             = a (stk) + sz;
  v->err             = top - 16u; /* its errno, then its C++ exception state */
  v->eh              = top - 12u;
  v->top             = top - 16u;
  std::memset (reinterpret_cast<void*> (static_cast<uintptr_t> (v->eh)), 0, 12u);
  *reinterpret_cast<int*> (static_cast<uintptr_t> (v->err)) = 0;
  memstat_fill (stk, top - 16u - a (stk));
#if ROOT_RV
  (void)kstk;
  v->ulim = v->err;
#else
  v->ulim = (v->slo + 4u + 100u + 7u) & ~7u;
  v->klim = (a (kstk) + 4u + 7u) & ~7u;
  v->plim = v->klim;
#endif
}

/* On the thread v is for: fn (a0, a1) in user mode; what it returns. */
static uint32_t
user_run (user_t* v, uint32_t fn, uint32_t a0, uint32_t a1)
{
  {
    scheduler::kernel_critical_section scs;
    v->th                           = &this_thread::thread ();
    s_user_cur[port_cpu_id () & 1u] = v;
    user_mpu_load (v);
  }
  v->usp           = v->top;
  const uint32_t r = user_enter (v, fn, a0, a1);
  scheduler::kernel_critical_section scs;
  v->th                           = nullptr;
  s_user_cur[port_cpu_id () & 1u] = nullptr;
  return r;
}

/* sys_thread_create, in the gate: the second thread's state, its OS
 * stack, and its own stack, from the app's heap. */
static void user_thread_free (proc_slot_t* p);

static bool
user_thread_prepare (proc_slot_t* p)
{
  /* p->user2 is set last: the switches on the other core look at it. */
  user_t* const v = reinterpret_cast<user_t*> (blk_alloc (pool (), sizeof (user_t)));
  p->kstack2      = pool_take (kUserStackBytes);
  {
    scheduler::kernel_critical_section scs;
    p->utstack = static_cast<uint8_t*> (app_heap_alloc (p, p->tstack_sz));
  }
  if (v == nullptr || p->kstack2 == nullptr || p->utstack == nullptr)
    {
      blk_free (pool (), v);
      user_thread_free (p);
      return false;
    }
  user_state (p, v, p->utstack, p->tstack_sz, p->kstack2);
  cpu_mb ();
  p->user2 = v;
  return true;
}

/* The second thread in user mode, on its own thread: fn (api, arg). */
static int
user_thread_run (proc_slot_t* p)
{
  return static_cast<int> (user_run (p->user2, static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p->worker_fn)),
                                     static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&s_user_api)),
                                     p->worker_arg));
}

/* After its join, or when the process goes: the thread no longer exists. */
static void
user_thread_free (proc_slot_t* p)
{
  if (p->utstack != nullptr)
    {
      scheduler::kernel_critical_section scs;
      app_heap_release (p, p->utstack);
    }
  blk_free (pool (), p->user2);
  blk_free (pool (), p->kstack2);
  p->utstack = nullptr;
  p->user2   = nullptr;
  p->kstack2 = nullptr;
}

/* A µOS++ thread of an app in user mode, while µOS++ makes it: thread k
 * of p (th[k]). The stack it was given becomes its stack in user mode,
 * an OS stack the µOS++ thread's; it starts in uos_user_entry. */
static void*
uos_user_entry (void* arg)
{
  user_t* const v = static_cast<user_t*> (arg);
  return reinterpret_cast<void*> (static_cast<uintptr_t> (user_run (v, v->tfn, v->targ, 0u)));
}

static void
user_uos_thread (proc_slot_t* p, unsigned k, thread::func_t& f, thread::func_args_t& a, void*& stack,
                 std::size_t& bytes)
{
  const uint32_t lo = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (stack));
  if (stack == nullptr || bytes < 256u || !user_mem_ok (p->user, lo, lo + bytes - 1u, true))
    app_fatal ("the stack of a µOS++ thread in user mode must be the app's");
  user_t* const  v    = reinterpret_cast<user_t*> (blk_alloc (pool (), sizeof (user_t)));
  uint8_t* const kstk = pool_take (kUserStackBytes);
  if (v == nullptr || kstk == nullptr)
    {
      blk_free (pool (), v);
      blk_free (pool (), kstk);
      app_fatal ("no SRAM for the OS stack of a µOS++ thread in user mode");
    }
  user_state (p, v, static_cast<uint8_t*> (stack), static_cast<uint32_t> (bytes), kstk);
  v->tfn  = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (f));
  v->targ = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (a));
  cpu_mb ();
  p->uks[k] = kstk;
  p->uu[k]  = v;
  f         = uos_user_entry;
  a         = v;
  stack     = kstk;
  bytes     = kUserStackBytes;
}

/* µOS++ thread k of p is gone (uos_thread_leave): its state, OS stack. */
static void
user_uos_thread_free (proc_slot_t* p, unsigned k)
{
  user_t* const v = p->uu[k];
  p->uu[k]        = nullptr;
  blk_free (pool (), v);
  blk_free (pool (), p->uks[k]);
  p->uks[k] = nullptr;
}

/* Its memory goes (elf_release): no thread of it runs any more. */
static void
user_release (proc_slot_t* p)
{
  if (p->user != nullptr)
    {
      scheduler::kernel_critical_section scs;
      if (p->user->th != nullptr)
        g_user_procs = g_user_procs - 1u;
      p->user->th = nullptr;
    }
  user_t* const u = p->user;
  p->user         = nullptr;
  p->utstack      = nullptr; /* in its heap, which goes too */
  user_thread_free (p);
  for (unsigned k = 2u; k < kMaxThreadsPerProc; ++k)
    {
      blk_free (pool (), p->uu[k]);
      blk_free (pool (), p->uks[k]);
      p->uu[k]  = nullptr;
      p->uks[k] = nullptr;
    }
  blk_free (pool (), u);
  blk_free (pool (), p->kstack);
  p->kstack    = nullptr;
  p->want_user = false;
}

#endif /* USER_MODE */

/* Code of the app, called by the OS in the app's own thread. */
static uint32_t
app_call (proc_slot_t* p, uint32_t fn, uint32_t a0, uint32_t a1)
{
#if USER_MODE
  if (p->user != nullptr)
    {
      p->user->usp = p->user->top;
      return user_enter (p->user, fn, a0, a1);
    }
#else
  (void)p;
#endif
  return reinterpret_cast<uint32_t (*) (uint32_t, uint32_t)> (fn) (a0, a1);
}
