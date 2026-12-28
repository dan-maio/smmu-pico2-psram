/*
 * app_end.hpp - ending an app from outside: a fault (invalid access, stack
 *               overflow, illegal instruction ...) or kill -9.
 *
 * Part of main.cpp (included there, once). A process with p->sig != 0 must
 * end. Each of its threads then runs app_end_main () on its own stack, from
 * the top:
 *   - the thread that faulted: its trap returns there (tlb_port_app_fault);
 *   - a thread that runs: at its next switch-out the kernel's hook edits its
 *     saved context, when it is in the app's own code (or, after a while,
 *     anywhere, if it holds no mutex);
 *   - a thread that waits in the OS and holds no mutex is ended by
 *     app_end_push (), called by whoever waits for the end: the second
 *     thread is killed, the first one, its parent, is left to the reaper.
 * The process slot is freed as usual, by proc_reap_slot (). A fault with the
 * kernel locked, or in OS code that holds a mutex, still stops the system:
 * what it protects may be half changed. Except the files' locks: s_fs_mtx,
 * s_fd_mtx and the card's (a bad buffer of a privileged app in a file
 * transfer). Its end gives them back: the file system is mounted again (its
 * cached FAT sector dropped), the card initialised again at its next use.
 */

constexpr int      kSigFault     = 11; /* SIGSEGV: exit code -11 */
constexpr int      kSigKill      = 9;  /* SIGKILL: exit code -9 */
constexpr unsigned kEndPatience  = 50; /* switch-outs before OS code will do */

static volatile uint32_t g_ending = 0u; /* processes with sig != 0 */

static bool
app_code_at (uint32_t pc)
{
  return pc - kAppStoreBase < kAppStoreBytes;
}

/* Code of the OS: flash below the app store, SRAM, the boot ROM. */
static bool
os_code_at (uint32_t pc)
{
  return (pc >= 0x10000000u && pc < kAppStoreBase) || pc - 0x20000000u < 0x82000u
         || pc < 0x8000u;
}

/* The process and the index in th[] of a thread; null: an OS thread. */
static proc_slot_t*
proc_of_thread (const thread* t, unsigned* idx)
{
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active && !proc_at (i)->is_guest)
      for (unsigned k = 0u; k < kMaxThreadsPerProc; ++k)
        if (proc_at (i)->th[k] == t)
          {
            *idx = k;
            return proc_at (i);
          }
  return nullptr;
}

static void app_end_push (proc_slot_t* p);

/* The mutexes t holds that cannot be given back: all but the files'. */
static unsigned
held_fixed (thread* t)
{
  return t->acquired_mutexes () - (s_fs_mtx.owner () == t) - (s_fd_mtx.owner () == t);
}

/* Where the threads of an ending process go. Little stack is needed here:
 * the reaper reports. */
[[noreturn]] static void
app_end_main (proc_slot_t* p, uint32_t idx)
{
  while (s_app_guard_mtx.owner () == &this_thread::thread ())
    s_app_guard_mtx.unlock (); /* it was in a static's constructor */
  if (s_fd_mtx.owner () == &this_thread::thread ())
    s_fd_mtx.unlock ();
  if (s_fs_mtx.owner () == &this_thread::thread ())
    {
      (void)fat32_mount (&g_fs); /* what it was changing may be half done */
      s_fs_mtx.unlock ();
    }
  if (idx == 0u)
    {
      p->exit_code = -static_cast<int> (p->sig);
      p->t_run1    = static_cast<uint32_t> (sysclock.now ());
      cpu_mb ();
      p->done = true;
    }
  else if (idx == 1u)
    {
      p->worker_rc = -static_cast<int> (p->sig);
      cpu_mb ();
      p->worker_done = true;
    }
  while (!p->done)
    {
      app_end_push (p);
      sysclock.sleep_for (2);
    }
  for (;;)
    this_thread::suspend (); /* until the reaper deletes this thread */
}

/* Entered with a new stack in the first argument (RISC-V traps and the
 * switch-out hook cannot change sp). */
[[noreturn]] __attribute__ ((naked)) static void
app_end_entry (uint32_t, proc_slot_t*, uint32_t)
{
#if ROOT_RV
  __asm__ volatile ("mv sp, a0\n\t.option push\n\t.option norelax\n\tla gp, __global_pointer$\n\t.option pop\n\t"
                    "mv tp, zero\n\tmv a0, a1\n\tmv a1, a2\n\tli ra, 0\n\ttail %0" ::"i"(app_end_main));
#else
  __asm__ volatile ("mov sp, r0\n\tmov r0, r1\n\tmov r1, r2\n\tmovs r2, #0\n\tmov lr, r2\n\tb %0"
                    ::"i"(app_end_main));
#endif
}

static uint32_t
stack_top_of (thread* t)
{
  auto& s = t->stack ();
  return static_cast<uint32_t> (reinterpret_cast<uintptr_t> (s.bottom ()) + s.size ()) & ~15u;
}

/* p must end by sig; the first reason stays. In a trap, or with the kernel
 * locked. */
static void
app_end_mark (proc_slot_t* p, int sig, const char* what, uint32_t pc, bool has_va, uint32_t va)
{
  if (p->sig != 0u)
    return;
  p->sig_what   = what;
  p->sig_pc     = pc;
  p->sig_va     = va;
  p->sig_has_va = has_va;
  p->end_tries  = 0u;
  p->stop_req   = true;
  cpu_mb ();
  p->sig   = static_cast<uint8_t> (sig);
  g_ending = g_ending + 1u;
}

extern "C" bool
tlb_port_app_fault (tlb_app_fault_t* f)
{
  thread*      t   = os::rtos::scheduler::current_thread_[port_cpu_id ()];
  unsigned     idx = 0u;
  proc_slot_t* p   = t ? proc_of_thread (t, &idx) : nullptr;
  if (p == nullptr || (p->ending & (1u << idx)) != 0u || (!f->irq_on && !tlb_port_sd_held ()))
    return false;
#if USER_MODE
  /* In user mode it holds nothing of the OS's, wherever its pc is. */
  const bool in_user = user_unpriv ();
  const bool its_own = !ROOT_RV && user_on_stack (reinterpret_cast<void*> (static_cast<uintptr_t> (f->sp)));
#else
  constexpr bool in_user = false, its_own = false;
#endif
#if ROOT_RV
  if (!in_user && f->has_va && f->va - guard_at (t) < kGuardBytes)
    {
      f->overflow = true; /* the guard below its stack */
      s_guard_hits++;
    }
#endif
  if (!in_user && !app_code_at (f->pc) && (os_code_at (f->pc) || f->overflow) && held_fixed (t) != 0u)
    return false;
  if (!f->irq_on)
    tlb_port_sd_recover (); /* in a file transfer, from its bad buffer */
  uint32_t lo = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (t->stack ().bottom ()));
  uint32_t hi = stack_top_of (t);
  if (in_user || its_own)
    {
      lo = s_user_cur[port_cpu_id () & 1u]->slo;
      hi = s_user_cur[port_cpu_id () & 1u]->shi;
    }
  const char*  what = f->what;
#if ROOT_RV
  if (in_user && f->has_va && f->va - lo < 32u + kGuardBytes)
    what = "stack overflow"; /* its guard (user_guard) */
  if (in_user)
    lo = user_floor (s_user_cur[port_cpu_id () & 1u]);
#endif
  if (f->overflow || f->sp < lo || f->sp > hi + 16u)
    what = "stack overflow";
  app_end_mark (p, kSigFault, what, f->pc, f->has_va, f->va);
  p->ending = static_cast<uint16_t> (p->ending | (1u << idx));
#if ROOT_RV
  f->entry  = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (app_end_entry));
  f->arg[0] = stack_top_of (t);
  f->arg[1] = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p));
  f->arg[2] = idx;
#else
  f->entry  = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (app_end_main));
  f->stack  = stack_top_of (t);
  f->arg[0] = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p));
  f->arg[1] = idx;
  user_leave ((static_cast<uint32_t> (reinterpret_cast<uintptr_t> (t->stack ().bottom ())) + 11u) & ~7u);
#endif
  return true;
}

/* The kernel's hook, for a running thread that is being switched out. */
extern "C" bool
os_rtos_thread_switch_out_hook (thread* t, void* frame, bool magic_ok)
{
#if USER_MODE
  const bool in_user = ROOT_RV ? (static_cast<uint32_t*> (frame)[32] & (3u << 11)) == 0u : user_unpriv ();
  const bool its_own = !ROOT_RV && user_on_stack (frame); /* the app's stack: also at both ends of a system call */
#else
  constexpr bool its_own = false;
  constexpr bool in_user = false;
#endif
  bool over = !magic_ok || (!its_own && static_cast<void*> (frame) < static_cast<void*> (t->stack ().bottom ()));
#if USER_MODE && ROOT_RV
  /* No stack limit register: its sp below its guard is an overflow that
   * jumped over it (a big frame), seen here if not at a fault before. */
  if (const user_t* const u = s_user_cur[port_cpu_id () & 1u]; in_user && u != nullptr)
    over = over || static_cast<uint32_t*> (frame)[2] < user_floor (u);
#endif
  if (!over && g_ending == 0u)
    return true;
  unsigned     idx = 0u;
  proc_slot_t* p   = proc_of_thread (t, &idx);
  if (p == nullptr)
    return !over;
  if ((p->ending & (1u << idx)) != 0u || (!over && p->sig == 0u))
    return true;
  uint32_t* w = static_cast<uint32_t*> (frame);
#if ROOT_RV
  const uint32_t pc = w[0];
#else
  /* r4-r11, EXC_RETURN, s16-s31 if it has used the FPU, then the hardware's
   * frame: r0-r3, r12, lr, pc, xPSR. */
  uint32_t* const hw = w + 9 + ((w[8] & 0x10u) ? 0 : 16);
  const uint32_t  pc = hw[6];
#endif
  if (!in_user && !app_code_at (pc))
    {
      const bool held = t->acquired_mutexes () != 0u;
      if (over && held_fixed (t) != 0u)
        return false; /* damaged, and in the middle of something */
      if (!over && (held || ++p->end_tries < kEndPatience))
        return true;
    }
  if (over)
    app_end_mark (p, kSigFault, "stack overflow", pc, false, 0u);
  p->ending = static_cast<uint16_t> (p->ending | (1u << idx));
#if ROOT_RV
  w[0]  = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (app_end_entry));
  w[1]  = 0u;
  w[10] = stack_top_of (t);
  w[11] = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p));
  w[12] = idx;
  if (in_user)
    {
      /* To the OS: M-mode, on its OS stack just above this frame, as in a
       * fault (tlb_emulate_rv.c): mscratch then stays 0. */
      w[2] = w[10] = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (w)) + PORT_CTX_SIZE;
      w[32] |= 3u << 11;
    }
#else
  hw[0] = stack_top_of (t);
  hw[1] = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p));
  hw[2] = idx;
  hw[6] = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (app_end_entry)) & ~1u;
  hw[7] = (hw[7] & (1u << 9)) | (1u << 24); /* Thumb, no IT block */
  user_leave (0u); /* no limit: app_end_entry changes the stack */
#endif
  return true;
}

/* Help an ending process on: end its threads that wait in the OS. Called
 * again and again by whoever waits (not in a trap). */
static void
app_end_push (proc_slot_t* p)
{
  if (p->is_guest)
    {
      if (p->guest_task < RV_MAX_TASKS)
        GUEST_BRIDGE->tasks[p->guest_task].stop_req = 2u;
      cpu_mb ();
#if !ROOT_RV
      /* Not at the same moment of the guest's loop each time: both cores run
       * on one clock, and this is called at whole milliseconds. */
      static uint32_t phase = 0u;
      phase                 = (phase + 37u) & 511u;
      for (uint32_t i = phase; i != 0u; --i)
        __asm__ volatile ("nop");
      if (g_core1_is_guest)
        rp2350::reg (RV_SIO_SOFTIRQ) = RV_SOFTIRQ_CORE1_SET;
#endif
      return;
    }
  thread* const self = &this_thread::thread ();
  scheduler::kernel_critical_section scs;
  for (unsigned i = 0u; i < 2u && p->active && p->sig != 0u; ++i)
    {
      thread* t = p->th[i];
      if (t == nullptr || t == self || t->state () != thread::state::suspended
          || (p->ending & (1u << i)) != 0u || t->acquired_mutexes () != 0u)
        continue;
      if (i == 1u && !p->worker_active)
        continue;
      if (i == 0u)
        {
          /* Not killed here: its children (the second thread, µOS++ threads
           * of the app) must go first. It sleeps on; the reaper ends it. */
          if (p->done)
            continue;
          p->exit_code = -static_cast<int> (p->sig);
          p->t_run1    = static_cast<uint32_t> (sysclock.now ());
          cpu_mb ();
          p->done = true;
        }
      else
        {
          p->ending = static_cast<uint16_t> (p->ending | (1u << i));
          t->kill ();
          p->worker_rc   = -static_cast<int> (p->sig);
          p->worker_done = true;
        }
    }
}

/* After a wait in the OS: a thread of an ending process does not go back to
 * the app (its first thread may have been counted as ended already). */
static void
app_end_stay (proc_slot_t* p)
{
  while (p != nullptr && !p->is_guest && p->sig != 0u)
    sysclock.sleep_for (1000);
}

/* The reaper, when the children are gone: the first thread, once it holds
 * no mutex (it may have got the one it waited for). */
static void
app_end_first (proc_slot_t* p)
{
  for (;;)
    {
      {
        scheduler::kernel_critical_section scs;
        if (p->th[0]->acquired_mutexes () == 0u)
          {
            p->th[0]->kill ();
            return;
          }
      }
      sysclock.sleep_for (1);
    }
}

/* kill -9: p must end now. */
static void
app_end_force (proc_slot_t* p)
{
  if (!p->is_guest)
    {
      scheduler::kernel_critical_section scs;
      if (p->active && !p->done)
        app_end_mark (p, kSigKill, "killed", 0u, false, 0u);
    }
  app_end_push (p);
}

/* The line at the end of a process that faulted. */
static void
app_end_report (proc_slot_t* p)
{
  if (p->sig != static_cast<uint8_t> (kSigFault)
      && !(p->is_guest && p->exit_code == -99 && p->sig_what != nullptr))
    return;
  char at[40] = "";
  if (p->sig_has_va)
    std::snprintf (at, sizeof at, " at 0x%08lx", static_cast<unsigned long> (p->sig_va));
  const uint32_t off = p->sig_pc - p->code_base;
  char           in[48] = "";
  if (p->sig_pc != 0u && off < p->code_len)
    std::snprintf (in, sizeof in, ", pc 0x%08lx (its code + 0x%lx)",
                   static_cast<unsigned long> (p->sig_pc), static_cast<unsigned long> (off));
  else if (p->sig_pc != 0u)
    std::snprintf (in, sizeof in, ", pc 0x%08lx", static_cast<unsigned long> (p->sig_pc));
  shprintf ("\n[%s] fault: %s%s%s: ended (pid %lu)\n", p->name, p->sig_what, at, in,
            static_cast<unsigned long> (p->pid));
}
