/*
 * main_rv.cpp - RP2350-UnixMixt Option 1C: Native 250 MHz Hazard3 RISC-V Root
 *               Kernel on micro-os-plus-iii-riscv SMP + libtlb_smmu_rv.a!
 *
 * Mirror image of Option 1B (ARM Root):
 *   - Default: ARCHSEL = 0x3 -> 2x Hazard3 RISC-V SMP (unpinned AFF=0+1!)
 *   - On exec/spawn of any ARM Cortex-M33 binary (UPIC, *.BIN):
 *       Core 1 automatically hot-switches live (zero reboot!) to ARM Cortex-M33
 *       (ARCHSEL = 0x1) running arm_sup.bin (with hardware FPv5-SP-D16 FPU!).
 *   - When the last ARM guest app exits or is killed:
 *       Core 1 automatically hot-switches back to 2x Hazard3 RISC-V SMP (0x3)!
 *   - Both RISC-V and ARM apps share the exact same FAT32 Partition 1, 1 GB
 *     microSD swap Partition 2, 255 MB private ASIDs, 1 MB POSIX SHM @ 0x6FF00000,
 *     and dynamic per-app PTY mux (mux.py)!
 */

#include <cmsis-plus/rtos/os.h>

#include <multicore.hpp>
#include <rp2350.hpp>
#include <uart.hpp>

#include <tlb_smmu/uos_smp.h>

#include "fat32.h"
#include "guest_bridge.h"
#include "seed_apps_rv.h"
#include "unix_abi.h"

namespace os
{
  namespace rtos
  {
    namespace scheduler
    {
      extern thread* os_idle_thread_core[OS_NCPU];
    }
  }
}

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace os::rtos;

#ifndef FRAMES_KB
#define FRAMES_KB 128u
#endif

#ifndef INTERACTIVE_SHELL
#define INTERACTIVE_SHELL 0
#endif

extern "C"
{
  void     aprintf (const char* fmt, ...);
  void     app_exit (int code);
  uint32_t app_cycles (void);
  uint32_t app_cpu_hz (void);
  unsigned port_cpu_id (void);
  void     port_smp_ipi (unsigned cpu);
}

static inline void
rv_fence (void)
{
  __asm__ volatile ("fence rw, rw" ::: "memory");
}

/* -------------------------------------------------------------------------
 * Dynamic On-Demand Per-App Virtual Terminal Multiplexer (UART0)
 * ------------------------------------------------------------------------- */

static volatile bool g_mux_mode  = false;
constexpr unsigned   kMaxAppTtys = 8u;
static mutex         s_tty_mtx{ "tty" };
static uint32_t      s_tty_mask = 0u;

static void
mux_ctrl (char op, unsigned ch, const char* info)
{
  if (!g_mux_mode)
    return;
  char frame[96];
  std::snprintf (frame, sizeof (frame), "\x1e%c%c%s\x1f", op,
                 static_cast<char> ('0' + (ch & 0xFu)), info ? info : "");
  uart::write (frame);
}

static void
mux_emit (unsigned ch, const char* s)
{
  if (!s || !*s)
    return;
  if (!g_mux_mode)
    {
      aprintf ("%s", s);
      return;
    }

  char        frame[300];
  const char* p = s;
  while (*p)
    {
      unsigned pos = 0u;
      frame[pos++] = '\x1e';
      frame[pos++] = static_cast<char> ('0' + (ch & 0xFu));
      while (*p && pos < sizeof (frame) - 2u)
        {
          char c = *p++;
          if (c == '\x1e' || c == '\x1f')
            continue;
          frame[pos++] = c;
        }
      frame[pos++] = '\x1f';
      frame[pos]   = '\0';
      uart::write (frame);
    }
}

static void
shprintf (const char* fmt, ...)
{
  char    buf[256];
  va_list ap;
  va_start (ap, fmt);
  std::vsnprintf (buf, sizeof (buf), fmt, ap);
  va_end (ap);
  mux_emit (0u, buf);
}

/* -------------------------------------------------------------------------
 * Kernel state: 128 KB SRAM frame pool, 16 MB linker VRAM buffer, FAT32 vol
 * ------------------------------------------------------------------------- */

static uint8_t s_frames[FRAMES_KB << 10] __attribute__ ((aligned (4096)));

TLB_VRAM_BSS static uint32_t g_kbuf_vram[4u << 20];

static fat32_vol_t g_fs;
static mutex       s_fs_mtx{ "fs" };
static int         s_pass = 0;
static int         s_fail = 0;

static void
check (bool cond, const char* msg)
{
  if (cond)
    s_pass++;
  else
    {
      s_fail++;
      aprintf ("  [FAIL] %s\n", msg);
    }
}

/* -------------------------------------------------------------------------
 * Process table (4 concurrent unpinned RV32 SMP / ARM guest slots)
 * ------------------------------------------------------------------------- */

constexpr unsigned kMaxProcs          = 4u;
constexpr unsigned kMaxThreadsPerProc = 2u;
constexpr unsigned kRxRingSize        = 64u;

struct proc_slot_t
{
  uint8_t        code[4096] __attribute__ ((aligned (32)));
  uint8_t        stack[kMaxThreadsPerProc][4096] __attribute__ ((aligned (16)));
  tlb_space_t    space;
  thread*        th[kMaxThreadsPerProc];
  char           name[16];
  uint32_t       pid;
  uint32_t       arg;
  unsigned       slot_idx;
  uint8_t        tty_ch;
  bool           is_arm; /* false = native Hazard3 RV32, true = ARM guest on Core 1 */
  uint32_t       code_len;
  uint32_t       entry_off;
  volatile bool  ready;
  volatile bool  done;
  volatile bool  stop_req;
  volatile int   exit_code;
  volatile bool  active;
  uint8_t        rx_buf[kRxRingSize];
  uint8_t        rx_head;
  uint8_t        rx_tail;
  upic_thread_fn worker_fn;
  uint32_t       worker_arg;
  volatile bool  worker_ready;
  volatile bool  worker_done;
  volatile int   worker_rc;
  volatile bool  worker_active;
  volatile uint8_t seen_cpu[2];
};

static proc_slot_t   s_procs[kMaxProcs];
static uint32_t      s_next_pid           = 1u;
static thread*       g_shell_thread       = nullptr;
static thread*       g_arm_proxy_thread   = nullptr;
static uint8_t       s_arm_proxy_stack[4096] __attribute__ ((aligned (16)));
static volatile bool g_core1_is_arm       = false;
static unsigned      g_arm_active_count   = 0u;
static uint32_t      g_arm_total_switches = 0u;

static proc_slot_t*
current_proc (void)
{
  unsigned cpu = port_cpu_id ();
  thread*  cur = os::rtos::scheduler::current_thread_[cpu];
  if (!cur)
    return nullptr;
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    if (s_procs[i].active)
      for (unsigned t = 0u; t < kMaxThreadsPerProc; ++t)
        if (s_procs[i].th[t] == cur)
          return &s_procs[i];
  return nullptr;
}

static unsigned
proc_ensure_tty_for (proc_slot_t* p)
{
  if (!p)
    return 0u;
  if (p->tty_ch != 0u)
    return p->tty_ch;

  s_tty_mtx.lock ();
  if (p->tty_ch == 0u)
    {
      for (unsigned ch = 1u; ch <= kMaxAppTtys; ++ch)
        {
          uint32_t bit = 1u << (ch - 1u);
          if ((s_tty_mask & bit) == 0u)
            {
              s_tty_mask |= bit;
              p->tty_ch = static_cast<uint8_t> (ch);
              char info[48];
              std::snprintf (info, sizeof (info), "%lu:%s",
                             static_cast<unsigned long> (p->pid), p->name);
              mux_ctrl ('O', ch, info);
              break;
            }
        }
    }
  unsigned ch = p->tty_ch;
  s_tty_mtx.unlock ();
  return ch;
}

static unsigned
current_proc_channel (void)
{
  return proc_ensure_tty_for (current_proc ());
}

static void
proc_release_tty (proc_slot_t* p, int exit_code, bool killed = false)
{
  if (!p || p->tty_ch == 0u)
    return;
  s_tty_mtx.lock ();
  unsigned ch = p->tty_ch;
  if (ch >= 1u && ch <= kMaxAppTtys)
    {
      char info[28];
      std::snprintf (info, sizeof (info), "%s0x%x", killed ? "K:" : "",
                     static_cast<unsigned> (exit_code));
      mux_ctrl ('C', ch, info);
      s_tty_mask &= ~(1u << (ch - 1u));
      p->tty_ch = 0u;
    }
  s_tty_mtx.unlock ();
}

/* -------------------------------------------------------------------------
 * Bidirectional UART0 RX Demuxer (Root ch 0 + dynamic PTYs ch 1..8)
 * ------------------------------------------------------------------------- */

static mutex   s_rx_mtx{ "rx" };
static uint8_t s_shell_rx[kRxRingSize];
static uint8_t s_shell_rx_head = 0u;
static uint8_t s_shell_rx_tail = 0u;
static uint8_t s_rx_state      = 0u;
static uint8_t s_rx_ch         = 0u;

static void
rx_push_byte_l (unsigned ch, uint8_t b)
{
  if (ch == 0u)
    {
      uint8_t next
          = static_cast<uint8_t> ((s_shell_rx_head + 1u) & (kRxRingSize - 1u));
      if (next != s_shell_rx_tail)
        {
          s_shell_rx[s_shell_rx_head] = b;
          s_shell_rx_head             = next;
        }
      return;
    }
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    {
      if (s_procs[i].active && s_procs[i].tty_ch == ch)
        {
          uint8_t next = static_cast<uint8_t> ((s_procs[i].rx_head + 1u)
                                               & (kRxRingSize - 1u));
          if (next != s_procs[i].rx_tail)
            {
              s_procs[i].rx_buf[s_procs[i].rx_head] = b;
              s_procs[i].rx_head                    = next;
            }
          return;
        }
    }
}

static void
uart0_rx_pump_l (void)
{
  constexpr uint32_t kUart0Dr = 0x40070000u;
  constexpr uint32_t kUart0Fr = 0x40070018u;
  constexpr uint32_t kFrRxfe  = 1u << 4;

  while ((rp2350::reg (kUart0Fr) & kFrRxfe) == 0u)
    {
      uint8_t b = static_cast<uint8_t> (rp2350::reg (kUart0Dr) & 0xFFu);
      if (!g_mux_mode)
        {
          s_rx_state = 0u;
          rx_push_byte_l (0u, b);
          continue;
        }
      if (s_rx_state == 0u)
        {
          if (b == 0x1Eu)
            s_rx_state = 1u;
          else
            rx_push_byte_l (0u, b);
        }
      else if (s_rx_state == 1u)
        {
          if (b == 'I')
            s_rx_state = 2u;
          else if (b >= '0' && b <= '8')
            {
              s_rx_ch    = static_cast<uint8_t> (b - '0');
              s_rx_state = 3u;
            }
          else
            s_rx_state = 0u;
        }
      else if (s_rx_state == 2u)
        {
          if (b >= '0' && b <= '8')
            {
              s_rx_ch    = static_cast<uint8_t> (b - '0');
              s_rx_state = 3u;
            }
          else
            s_rx_state = 0u;
        }
      else
        {
          if (b == 0x1Fu)
            s_rx_state = 0u;
          else if (b == 0x1Eu)
            s_rx_state = 1u;
          else
            rx_push_byte_l (s_rx_ch, b);
        }
    }
}

static void
proc_inject_rx_str (const char* app_name, const char* s)
{
  s_rx_mtx.lock ();
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    {
      if (s_procs[i].active && std::strcmp (s_procs[i].name, app_name) == 0)
        {
          for (const char* p = s; *p; ++p)
            {
              uint8_t next = static_cast<uint8_t> ((s_procs[i].rx_head + 1u)
                                                   & (kRxRingSize - 1u));
              if (next != s_procs[i].rx_tail)
                {
                  s_procs[i].rx_buf[s_procs[i].rx_head]
                      = static_cast<uint8_t> (*p);
                  s_procs[i].rx_head = next;
                }
            }
          break;
        }
    }
  s_rx_mtx.unlock ();
}

/* -------------------------------------------------------------------------
 * Native Hazard3 RISC-V Syscall Table (25 syscalls, unix_abi.h)
 * ------------------------------------------------------------------------- */

static void
sys_puts (const char* s)
{
  mux_emit (current_proc_channel (), s ? s : "");
}

static void
sys_put_hex (const char* p, uint32_t v)
{
  char buf[128];
  std::snprintf (buf, sizeof (buf), "%s0x%08lx\n", p ? p : "",
                 static_cast<unsigned long> (v));
  mux_emit (current_proc_channel (), buf);
}

static void
sys_put_dec (const char* p, uint32_t v)
{
  char buf[128];
  std::snprintf (buf, sizeof (buf), "%s%lu\n", p ? p : "",
                 static_cast<unsigned long> (v));
  mux_emit (current_proc_channel (), buf);
}

static void*
sys_mmap (void* addr, size_t len, uint32_t prot, uint32_t flags)
{
  return tlb_mmap (addr, len, prot, flags, nullptr, 0u);
}

static int
sys_munmap (void* addr, size_t len)
{
  return tlb_munmap (addr, len);
}

static int
sys_mprotect (void* addr, size_t len, uint32_t prot)
{
  return tlb_mprotect (addr, len, prot);
}

static void*
sys_vmalloc (size_t bytes)
{
  return tlb_vmalloc (bytes);
}

static void
sys_vfree (void* ptr)
{
  tlb_vfree (ptr);
}

static uint32_t
sys_getpid (void)
{
  proc_slot_t* p = current_proc ();
  return p ? p->pid : 0u;
}

static uint32_t
sys_getcpu (void)
{
  unsigned     cpu = port_cpu_id () & 1u;
  proc_slot_t* p   = current_proc ();
  if (p)
    p->seen_cpu[cpu] = 1u;
  return cpu;
}

static uint32_t
sys_getasid (void)
{
  tlb_space_t* sp = tlb_current_space ();
  return sp ? sp->asid : 0u;
}

static uint32_t
sys_cycles (void)
{
  return app_cycles ();
}

static int
sys_write_file (const char* name, const void* data, uint32_t len)
{
  s_fs_mtx.lock ();
  int r = fat32_write_file (&g_fs, name, data, len);
  s_fs_mtx.unlock ();
  return r;
}

static int
sys_read_file (const char* name, void* dst, uint32_t max_len, uint32_t* out_len)
{
  s_fs_mtx.lock ();
  int r = fat32_read_file (&g_fs, name, dst, max_len, out_len);
  s_fs_mtx.unlock ();
  return r;
}

static void
sys_yield (void)
{
  this_thread::yield ();
}

static void
sys_sleep_ms (uint32_t ms)
{
  sysclock.sleep_for (ms);
}

static int
sys_should_stop (void)
{
  proc_slot_t* p = current_proc ();
  return (p && p->stop_req) ? 1 : 0;
}

static void*
sys_shm_open (const char* name, size_t bytes, uint32_t flags)
{
  return tlb_shm_open (name, bytes, flags);
}

static int
sys_shm_close (const char* name)
{
  return tlb_shm_close (name);
}

static int
sys_shm_unlink (const char* name)
{
  return tlb_shm_unlink (name);
}

static int
proc_rx_pop_for (proc_slot_t* p)
{
  if (!p)
    return -1;
  (void)proc_ensure_tty_for (p);
  s_rx_mtx.lock ();
  uart0_rx_pump_l ();
  int ret = -1;
  if (p->rx_tail != p->rx_head)
    {
      ret        = static_cast<int> (p->rx_buf[p->rx_tail]);
      p->rx_tail = static_cast<uint8_t> ((p->rx_tail + 1u) & (kRxRingSize - 1u));
    }
  s_rx_mtx.unlock ();
  return ret;
}

static int
sys_getc_nonblock (void)
{
  return proc_rx_pop_for (current_proc ());
}

static int
sys_getc (void)
{
  proc_slot_t* p = current_proc ();
  if (!p)
    return -1;
  (void)current_proc_channel ();
  while (!p->stop_req)
    {
      int c = sys_getc_nonblock ();
      if (c >= 0)
        return c;
      sysclock.sleep_for (5);
    }
  return -1;
}

static uint32_t
sys_atomic_add (volatile uint32_t* addr, uint32_t delta)
{
  uint32_t va = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (addr));
  if ((va - 0x60000000u) < 0x10000000u)
    {
      uint32_t old_v = 0u;
      (void)tlb_space_amo (tlb_current_space (), va, 0x00u, delta, &old_v);
      return old_v;
    }
  return __atomic_fetch_add (addr, delta, __ATOMIC_SEQ_CST);
}

static int sys_thread_create (upic_thread_fn fn, uint32_t arg);
static int sys_thread_join (int tid);

static const unix_api_t g_unix_api = {
  sys_puts,          sys_put_hex,    sys_put_dec,    sys_mmap,
  sys_munmap,        sys_mprotect,   sys_vmalloc,    sys_vfree,
  sys_getpid,        sys_getcpu,     sys_getasid,    sys_cycles,
  sys_write_file,    sys_read_file,  sys_yield,      sys_thread_create,
  sys_thread_join,   sys_sleep_ms,   sys_should_stop, sys_shm_open,
  sys_shm_close,     sys_shm_unlink, sys_getc,       sys_getc_nonblock,
  sys_atomic_add
};

/* -------------------------------------------------------------------------
 * Native Hazard3 RISC-V Process & Worker Thread Trampolines (unpinned 0+1!)
 * ------------------------------------------------------------------------- */

static void*
worker_trampoline (void* arg)
{
  proc_slot_t* p = static_cast<proc_slot_t*> (arg);
  while (!p->worker_ready)
    this_thread::yield ();

  p->seen_cpu[port_cpu_id () & 1u] = 1u;
  __asm__ volatile ("fence.i" ::: "memory");

  int rc                           = p->worker_fn (&g_unix_api, p->worker_arg);
  p->seen_cpu[port_cpu_id () & 1u] = 1u;
  p->worker_rc                     = rc;
  rv_fence ();
  p->worker_done = true;
  return nullptr;
}

static int
sys_thread_create (upic_thread_fn fn, uint32_t arg)
{
  proc_slot_t* p = current_proc ();
  if (!p || !fn || p->worker_active)
    return -1;

  p->worker_fn     = fn;
  p->worker_arg    = arg;
  p->worker_ready  = false;
  p->worker_done   = false;
  p->worker_rc     = 0;
  p->worker_active = true;

  thread::attributes attr = thread::initializer;
  attr.th_stack_address    = p->stack[1];
  attr.th_stack_size_bytes = sizeof (p->stack[1]);
  p->th[1]                 = new thread ("urv-w", worker_trampoline, p, attr);
  tlb_uos_bind_thread (p->th[1], &p->space);
  p->th[1]->cpu_affinity (g_core1_is_arm ? 0x1u : 0x3u);
  rv_fence ();
  p->worker_ready = true;
  if (!g_core1_is_arm)
    port_smp_ipi (1u ^ (port_cpu_id () & 1u));
  return 1;
}

static int
sys_thread_join (int tid)
{
  proc_slot_t* p = current_proc ();
  if (!p || tid != 1 || !p->worker_active)
    return -1;

  while (!p->worker_done)
    sysclock.sleep_for (1);
  sysclock.sleep_for (2);

  int rc = p->worker_rc;
  tlb_uos_unbind_thread (p->th[1]);
  delete p->th[1];
  p->th[1]         = nullptr;
  p->worker_active = false;
  return rc;
}

static void*
proc_trampoline (void* arg)
{
  proc_slot_t* p = static_cast<proc_slot_t*> (arg);
  while (!p->ready)
    this_thread::yield ();

  p->seen_cpu[port_cpu_id () & 1u] = 1u;
  __asm__ volatile ("fence.i" ::: "memory");

  uintptr_t     entry_addr = reinterpret_cast<uintptr_t> (p->code) + p->entry_off;
  upic_entry_fn entry      = reinterpret_cast<upic_entry_fn> (entry_addr);

  int rc                           = entry (&g_unix_api, p->arg);
  p->seen_cpu[port_cpu_id () & 1u] = 1u;
  p->exit_code                     = rc;
  rv_fence ();
  p->done = true;
  return nullptr;
}

/* -------------------------------------------------------------------------
 * Dynamic Heterogeneous Core 1 Auto-Switcher (Hazard3 RV32 <-> ARM Cortex-M33)
 *
 *   - Default: ARCHSEL = 0x3 -> 2x Hazard3 RISC-V SMP (unpinned 0+1!)
 *   - On exec/spawn of an ARM binary (UPIC, *.BIN):
 *       1. Pin RV32 threads to Core 0 and wait until Core 1 is idle.
 *       2. Copy arm_sup.bin into 0x2007C000, set ARCHSEL = 0x1.
 *       3. Pulse PSM_FRCE_OFF.PROC1 & launch Core 1 via bootrom FIFO!
 *   - When the last ARM guest exits or is killed:
 *       1. Halt arm_sup, call tlb_uos_smp_relaunch_core1_rv() (ARCHSEL = 0x3).
 *       2. Unpin RV32 threads back to Core 0 + Core 1 (full 2xRV32 SMP!).
 * ------------------------------------------------------------------------- */

static void
launch_core1_raw (uint32_t vtor, uint32_t sp, uint32_t entry)
{
  constexpr uint32_t kPsmFrceOff      = rp2350::PSM_BASE + 0x04u;
  constexpr uint32_t kPsmFrceOffProc1 = 1u << 24;

  rp2350::reg (kPsmFrceOff) |= kPsmFrceOffProc1;
  while ((rp2350::reg (kPsmFrceOff) & kPsmFrceOffProc1) == 0u)
    {
    }
  rp2350::reg (kPsmFrceOff) &= ~kPsmFrceOffProc1;

  while (rp2350::reg (rp2350::SIO_FIFO_ST) & rp2350::FIFO_ST_VLD)
    {
      volatile uint32_t sink = rp2350::reg (rp2350::SIO_FIFO_RD);
      (void)sink;
    }
  for (uint32_t guard = 0u; guard < 2000000u; ++guard)
    {
      if (rp2350::reg (rp2350::SIO_FIFO_ST) & rp2350::FIFO_ST_VLD)
        {
          volatile uint32_t sink = rp2350::reg (rp2350::SIO_FIFO_RD);
          (void)sink;
          break;
        }
    }

  const uint32_t seq[6] = { 0u, 0u, 1u, vtor, sp, entry };
  unsigned       i      = 0u;
  while (i < 6u)
    {
      uint32_t cmd = seq[i];
      if (cmd == 0u)
        {
          while (rp2350::reg (rp2350::SIO_FIFO_ST) & rp2350::FIFO_ST_VLD)
            {
              volatile uint32_t sink = rp2350::reg (rp2350::SIO_FIFO_RD);
              (void)sink;
            }
          rp2350::h3_unblock ();
        }
      while ((rp2350::reg (rp2350::SIO_FIFO_ST) & rp2350::FIFO_ST_RDY) == 0u)
        {
        }
      rp2350::reg (rp2350::SIO_FIFO_WR) = cmd;
      rp2350::h3_unblock ();
      while ((rp2350::reg (rp2350::SIO_FIFO_ST) & rp2350::FIFO_ST_VLD) == 0u)
        {
        }
      uint32_t rsp = rp2350::reg (rp2350::SIO_FIFO_RD);
      i            = (rsp == cmd) ? (i + 1u) : 0u;
    }
}

static int
core1_ensure_arm (void)
{
  if (g_core1_is_arm)
    return 0;

  if (g_shell_thread)
    g_shell_thread->cpu_affinity (0x1u);
  if (g_arm_proxy_thread)
    g_arm_proxy_thread->cpu_affinity (0x1u);
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    if (s_procs[i].active && !s_procs[i].is_arm)
      for (unsigned t = 0u; t < kMaxThreadsPerProc; ++t)
        if (s_procs[i].th[t])
          s_procs[i].th[t]->cpu_affinity (0x1u);

  while (port_cpu_id () != 0u)
    this_thread::yield ();

  port_smp_ipi (1u);
  for (unsigned ms = 0u; ms < 40u; ++ms)
    {
      if (os::rtos::scheduler::current_thread_[1]
          == os::rtos::scheduler::os_idle_thread_core[1])
        break;
      port_smp_ipi (1u);
      sysclock.sleep_for (1);
    }

  std::memcpy (reinterpret_cast<void*> (ARM_SUP_BASE), g_seed_arm_sup_bin,
               sizeof (g_seed_arm_sup_bin));
  std::memset (GUEST_BRIDGE, 0, sizeof (rv_bridge_t));

  uint32_t arm_entry = 0u;
  std::memcpy (&arm_entry, g_seed_arm_sup_bin + 4u, 4u); /* vector[1] = Reset|1 */

  constexpr uint32_t kOtpArchsel = 0x40120158u;
  rp2350::reg (kOtpArchsel)      = 0x1u; /* Core 0 = RV32, Core 1 = ARM! */
  __asm__ volatile ("fence iorw, iorw" ::: "memory");

  launch_core1_raw (ARM_SUP_BASE, GUEST_SUP_STACK_TOP, arm_entry);

  for (unsigned ms = 0u; ms < 50u; ++ms)
    {
      if (GUEST_BRIDGE->sup_alive == ARM_SUP_ALIVE_MAGIC)
        break;
      sysclock.sleep_for (1);
    }

  if (GUEST_BRIDGE->sup_alive != ARM_SUP_ALIVE_MAGIC)
    {
      shprintf ("  [hetero] ERROR: Core 1 ARM Cortex-M33 supervisor did not boot!\n");
      tlb_uos_smp_relaunch_core1_rv ();
      return -1;
    }

  g_core1_is_arm = true;
  g_arm_total_switches++;
  shprintf ("  [hetero] Core 1 switched: Hazard3 RISC-V -> ARM Cortex-M33 (ARCHSEL=0x%lx)\n",
            static_cast<unsigned long> (rp2350::reg (0x4012015Cu) & 3u));
  return 0;
}

static void
core1_restore_rv (void)
{
  if (!g_core1_is_arm)
    return;

  uint32_t arm_faults = GUEST_BRIDGE->fault_count;
  uint32_t bad_mc     = GUEST_BRIDGE->bad_mcause;
  if (bad_mc != 0u)
    shprintf ("  [hetero] WARNING: ARM guest unhandled fault cause=0x%08lx "
              "pc=0x%08lx va=0x%08lx insn=0x%08lx\n",
              static_cast<unsigned long> (bad_mc),
              static_cast<unsigned long> (GUEST_BRIDGE->bad_mepc),
              static_cast<unsigned long> (GUEST_BRIDGE->bad_va),
              static_cast<unsigned long> (GUEST_BRIDGE->bad_insn));

  GUEST_BRIDGE->sup_halt_req = 1u;
  rv_fence ();
  for (unsigned ms = 0u; ms < 30u; ++ms)
    {
      if (GUEST_BRIDGE->sup_halted != 0u)
        break;
      sysclock.sleep_for (1);
    }

  g_core1_is_arm = false;
  tlb_uos_smp_relaunch_core1_rv ();

  if (g_shell_thread)
    g_shell_thread->cpu_affinity (0x3u);
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    if (s_procs[i].active && !s_procs[i].is_arm)
      for (unsigned t = 0u; t < kMaxThreadsPerProc; ++t)
        if (s_procs[i].th[t])
          s_procs[i].th[t]->cpu_affinity (0x3u);
  port_smp_ipi (1u);

  g_arm_total_switches++;
  shprintf ("  [hetero] Core 1 restored: ARM Cortex-M33 -> Hazard3 RISC-V SMP "
            "(ARCHSEL=0x%lx, arm_traps=%lu)\n",
            static_cast<unsigned long> (rp2350::reg (0x4012015Cu) & 3u),
            static_cast<unsigned long> (arm_faults));
}

/* Core 0 RISC-V RPC proxy thread servicing Core 1 ARM guest syscalls & VRAM traps. */
static void*
arm_proxy_func (void*)
{
  for (;;)
    {
      if (!g_core1_is_arm)
        {
          sysclock.sleep_for (10);
          continue;
        }

      rv_bridge_t* b = GUEST_BRIDGE;

      for (unsigned i = 0u; i < kMaxProcs; ++i)
        {
          if (s_procs[i].active && s_procs[i].is_arm && !s_procs[i].done
              && b->tasks[i].state == RV_TASK_DONE)
            {
              s_procs[i].exit_code = b->tasks[i].exit_code;
              rv_fence ();
              s_procs[i].done = true;
            }
        }

      for (unsigned burst = 0u; burst < 16u && g_core1_is_arm; ++burst)
        {
          uint32_t req = b->rpc_req_seq;
          if (req == b->rpc_ack_seq)
            break;
          rv_fence ();

          unsigned     slot = b->rpc_slot;
          proc_slot_t* p    = (slot < kMaxProcs && s_procs[slot].active)
                                  ? &s_procs[slot]
                                  : nullptr;
          int32_t      ret  = -1;
          uint32_t     out  = 0u;

          if (p)
            {
              switch (b->rpc_op)
                {
                case RV_RPC_PUTS:
                  {
                    const char* s = reinterpret_cast<const char*> (
                        static_cast<uintptr_t> (b->rpc_a0));
                    mux_emit (proc_ensure_tty_for (p), s ? s : "");
                    ret = 0;
                    break;
                  }
                case RV_RPC_PUT_HEX:
                  {
                    const char* pfx = reinterpret_cast<const char*> (
                        static_cast<uintptr_t> (b->rpc_a0));
                    char buf[128];
                    std::snprintf (buf, sizeof (buf), "%s0x%08lx\n",
                                   pfx ? pfx : "",
                                   static_cast<unsigned long> (b->rpc_a1));
                    mux_emit (proc_ensure_tty_for (p), buf);
                    ret = 0;
                    break;
                  }
                case RV_RPC_PUT_DEC:
                  {
                    const char* pfx = reinterpret_cast<const char*> (
                        static_cast<uintptr_t> (b->rpc_a0));
                    char buf[128];
                    std::snprintf (buf, sizeof (buf), "%s%lu\n",
                                   pfx ? pfx : "",
                                   static_cast<unsigned long> (b->rpc_a1));
                    mux_emit (proc_ensure_tty_for (p), buf);
                    ret = 0;
                    break;
                  }
                case RV_RPC_MMAP:
                  {
                    void* r = tlb_mmap_in (
                        &p->space,
                        reinterpret_cast<void*> (
                            static_cast<uintptr_t> (b->rpc_a0)),
                        static_cast<size_t> (b->rpc_a1), b->rpc_a2, b->rpc_a3,
                        nullptr, 0u);
                    out = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (r));
                    ret = (r == TLB_MAP_FAILED) ? -1 : 0;
                    break;
                  }
                case RV_RPC_MUNMAP:
                  ret = tlb_munmap_in (
                      &p->space,
                      reinterpret_cast<void*> (
                          static_cast<uintptr_t> (b->rpc_a0)),
                      static_cast<size_t> (b->rpc_a1));
                  break;
                case RV_RPC_MPROTECT:
                  ret = tlb_protect_range (&p->space, b->rpc_a0, b->rpc_a1,
                                           b->rpc_a2);
                  break;
                case RV_RPC_VMALLOC:
                  {
                    void* r = tlb_mmap_in (&p->space, nullptr,
                                           static_cast<size_t> (b->rpc_a0),
                                           TLB_PROT_RW,
                                           TLB_MAP_ANON | TLB_MAP_GUARD,
                                           nullptr, 0u);
                    if (r == TLB_MAP_FAILED)
                      {
                        out = 0u;
                        ret = -1;
                      }
                    else
                      {
                        out = static_cast<uint32_t> (
                            reinterpret_cast<uintptr_t> (r));
                        ret = 0;
                      }
                    break;
                  }
                case RV_RPC_VFREE:
                  {
                    uint32_t va = b->rpc_a0;
                    ret         = 0;
                    for (unsigned v = 0u; v < TLB_MAX_VMAS; ++v)
                      {
                        if (p->space.vmas[v].in_use
                            && p->space.vmas[v].start == va)
                          {
                            ret = tlb_munmap_in (
                                &p->space,
                                reinterpret_cast<void*> (
                                    static_cast<uintptr_t> (va)),
                                p->space.vmas[v].end - p->space.vmas[v].start);
                            break;
                          }
                      }
                    break;
                  }
                case RV_RPC_GETPID:
                  out = p->pid;
                  ret = 0;
                  break;
                case RV_RPC_GETASID:
                  out = p->space.asid;
                  ret = 0;
                  break;
                case RV_RPC_WRITE_FILE:
                  {
                    const char* nm = reinterpret_cast<const char*> (
                        static_cast<uintptr_t> (b->rpc_a0));
                    const void* dt = reinterpret_cast<const void*> (
                        static_cast<uintptr_t> (b->rpc_a1));
                    s_fs_mtx.lock ();
                    ret = fat32_write_file (&g_fs, nm, dt, b->rpc_a2);
                    s_fs_mtx.unlock ();
                    break;
                  }
                case RV_RPC_READ_FILE:
                  {
                    const char* nm = reinterpret_cast<const char*> (
                        static_cast<uintptr_t> (b->rpc_a0));
                    void* dst = reinterpret_cast<void*> (
                        static_cast<uintptr_t> (b->rpc_a1));
                    uint32_t got = 0u;
                    s_fs_mtx.lock ();
                    ret = fat32_read_file (&g_fs, nm, dst, b->rpc_a2, &got);
                    s_fs_mtx.unlock ();
                    out = got;
                    break;
                  }
                case RV_RPC_SHM_OPEN:
                  {
                    const char* nm = reinterpret_cast<const char*> (
                        static_cast<uintptr_t> (b->rpc_a0));
                    void* r = tlb_shm_open (nm, static_cast<size_t> (b->rpc_a1),
                                            b->rpc_a2);
                    out = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (r));
                    ret = r ? 0 : -1;
                    break;
                  }
                case RV_RPC_SHM_CLOSE:
                  ret = tlb_shm_close (reinterpret_cast<const char*> (
                      static_cast<uintptr_t> (b->rpc_a0)));
                  break;
                case RV_RPC_SHM_UNLINK:
                  ret = tlb_shm_unlink (reinterpret_cast<const char*> (
                      static_cast<uintptr_t> (b->rpc_a0)));
                  break;
                case RV_RPC_GETC_NONBLOCK:
                  ret = proc_rx_pop_for (p);
                  break;
                case RV_RPC_VMEM_READ:
                  {
                    uint32_t val = 0u;
                    ret = tlb_space_access (&p->space, b->rpc_a0, b->rpc_a1,
                                            false, &val);
                    out = val;
                    break;
                  }
                case RV_RPC_VMEM_WRITE:
                  {
                    uint32_t val = b->rpc_a2;
                    ret = tlb_space_access (&p->space, b->rpc_a0, b->rpc_a1,
                                            true, &val);
                    break;
                  }
                case RV_RPC_VMEM_AMO:
                  {
                    uint32_t old_v = 0u;
                    ret = tlb_space_amo (&p->space, b->rpc_a0, b->rpc_a1,
                                         b->rpc_a2, &old_v);
                    out = old_v;
                    break;
                  }
                case RV_RPC_VMEM_LR:
                  {
                    uint32_t val = 0u;
                    ret = tlb_space_lr (&p->space, 1u, b->rpc_a0, &val);
                    out = val;
                    break;
                  }
                case RV_RPC_VMEM_SC:
                  {
                    uint32_t st = 1u;
                    ret = tlb_space_sc (&p->space, 1u, b->rpc_a0, b->rpc_a1, &st);
                    out = st;
                    break;
                  }
                default:
                  ret = -1;
                  break;
                }
            }

          b->rpc_ret = ret;
          b->rpc_out = out;
          rv_fence ();
          b->rpc_ack_seq = req;
        }

      this_thread::yield ();
    }
  return nullptr;
}

static int
proc_spawn (unsigned slot, const char* filename, uint32_t arg)
{
  if (slot >= kMaxProcs || s_procs[slot].active)
    return -1;

  proc_slot_t* p = &s_procs[slot];
  std::memset (p->code, 0, sizeof (p->code));

  uint32_t flen = 0u;
  s_fs_mtx.lock ();
  int fr = fat32_read_file (&g_fs, filename, p->code, sizeof (p->code), &flen);
  s_fs_mtx.unlock ();
  if (fr != 0 || flen < sizeof (upic_header_t))
    {
      shprintf ("exec: cannot read '%s' from FAT32\n", filename);
      return -2;
    }

  const upic_header_t* hdr    = reinterpret_cast<const upic_header_t*> (p->code);
  bool                 is_arm = (hdr->magic == UPIC_MAGIC);
  if ((hdr->magic != URV3_MAGIC && !is_arm) || hdr->entry_offset >= flen)
    {
      shprintf ("exec: '%s' invalid header (magic=0x%08lx; expect URV3 or UPIC)\n",
                filename, static_cast<unsigned long> (hdr->magic));
      return -3;
    }

  std::snprintf (p->name, sizeof (p->name), "%s", filename);
  p->pid           = s_next_pid++;
  p->arg           = arg;
  p->slot_idx      = slot;
  p->tty_ch        = 0u;
  p->is_arm        = is_arm;
  p->code_len      = flen;
  p->entry_off     = hdr->entry_offset;
  p->th[0]         = nullptr;
  p->th[1]         = nullptr;
  p->ready         = false;
  p->done          = false;
  p->stop_req      = false;
  p->exit_code     = -999;
  p->rx_head       = 0u;
  p->rx_tail       = 0u;
  p->worker_fn     = nullptr;
  p->worker_arg    = 0u;
  p->worker_ready  = false;
  p->worker_done   = false;
  p->worker_rc     = 0;
  p->worker_active = false;
  p->seen_cpu[0]   = 0u;
  p->seen_cpu[1]   = is_arm ? 1u : 0u;
  p->active        = true;

  if (tlb_space_init (&p->space, p->name) != TLB_OK)
    {
      p->active = false;
      return -4;
    }

  if (is_arm)
    {
      if (core1_ensure_arm () != 0)
        {
          tlb_space_destroy (&p->space);
          p->active = false;
          return -5;
        }
      g_arm_active_count++;
      rv_task_slot_t* gt = &GUEST_BRIDGE->tasks[slot];
      gt->code_addr = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p->code));
      gt->entry_off = p->entry_off;
      gt->arg       = p->arg;
      gt->stack_top = static_cast<uint32_t> (
          reinterpret_cast<uintptr_t> (p->stack[0] + sizeof (p->stack[0])));
      gt->stop_req  = 0u;
      gt->exit_code = 0;
      gt->state     = RV_TASK_IDLE;
      rv_fence ();
      gt->cmd = 1u;
      return 0;
    }

  thread::attributes attr = thread::initializer;
  attr.th_stack_address    = p->stack[0];
  attr.th_stack_size_bytes = sizeof (p->stack[0]);
  p->th[0]                 = new thread (p->name, proc_trampoline, p, attr);
  tlb_uos_bind_thread (p->th[0], &p->space);
  p->th[0]->cpu_affinity (g_core1_is_arm ? 0x1u : 0x3u);
  rv_fence ();
  p->ready = true;
  if (!g_core1_is_arm)
    port_smp_ipi (1u ^ (port_cpu_id () & 1u));
  return 0;
}

static int
proc_reap_slot (unsigned slot, uint8_t* out_cpu_mask = nullptr,
                bool killed = false)
{
  proc_slot_t* p = &s_procs[slot];
  if (p->is_arm)
    {
      if (out_cpu_mask)
        *out_cpu_mask = 2u; /* Core 1 (ARM Cortex-M33 guest) */
      int rc = p->exit_code;
      proc_release_tty (p, rc, killed);
      tlb_space_destroy (&p->space);
      GUEST_BRIDGE->tasks[slot].state    = RV_TASK_IDLE;
      GUEST_BRIDGE->tasks[slot].stop_req = 0u;
      p->active                          = false;
      p->is_arm                          = false;
      if (g_arm_active_count > 0u)
        g_arm_active_count--;
      if (g_arm_active_count == 0u)
        core1_restore_rv ();
      return rc;
    }

  if (p->worker_active && p->th[1])
    {
      while (!p->worker_done)
        sysclock.sleep_for (2);
      sysclock.sleep_for (4);
      tlb_uos_unbind_thread (p->th[1]);
      delete p->th[1];
      p->th[1]         = nullptr;
      p->worker_active = false;
    }
  sysclock.sleep_for (4);

  if (out_cpu_mask)
    *out_cpu_mask = static_cast<uint8_t> ((p->seen_cpu[0] ? 1u : 0u)
                                          | (p->seen_cpu[1] ? 2u : 0u));

  int rc = p->exit_code;
  proc_release_tty (p, rc, killed);
  tlb_uos_unbind_thread (p->th[0]);
  tlb_space_destroy (&p->space);
  delete p->th[0];
  p->th[0]  = nullptr;
  p->active = false;
  return rc;
}

static void
proc_reap_finished (void)
{
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    if (s_procs[i].active && s_procs[i].done)
      (void)proc_reap_slot (i);
}

static int
proc_find_free_slot (void)
{
  proc_reap_finished ();
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    if (!s_procs[i].active)
      return static_cast<int> (i);
  return -1;
}

static char
to_upper_ascii (char c)
{
  return (c >= 'a' && c <= 'z') ? static_cast<char> (c - 'a' + 'A') : c;
}

static bool
proc_name_matches (const char* proc_name, const char* pat)
{
  const char* a = proc_name;
  const char* b = pat;
  while (*a && *b)
    {
      if (to_upper_ascii (*a) != to_upper_ascii (*b))
        return false;
      a++;
      b++;
    }
  if (*a == '\0' && *b == '\0')
    return true;
  if (*b == '\0' && a[0] == '.' && to_upper_ascii (a[1]) == 'B'
      && to_upper_ascii (a[2]) == 'I' && to_upper_ascii (a[3]) == 'N'
      && a[4] == '\0')
    return true;
  return false;
}

static bool
is_all_digits (const char* s)
{
  if (!s || !*s)
    return false;
  while (*s)
    {
      if (*s < '0' || *s > '9')
        return false;
      s++;
    }
  return true;
}

static bool
uart0_poll_ctrl_c (void)
{
  constexpr uint32_t kUart0Dr = 0x40070000u;
  constexpr uint32_t kUart0Fr = 0x40070018u;
  constexpr uint32_t kFrRxfe  = 1u << 4;
  bool               got_c    = false;
  while ((rp2350::reg (kUart0Fr) & kFrRxfe) == 0u)
    {
      uint8_t ch = static_cast<uint8_t> (rp2350::reg (kUart0Dr) & 0xFFu);
      if (ch == 0x03u)
        got_c = true;
    }
  return got_c;
}

static const char*
cpu_mask_str (uint8_t m)
{
  if (m == 3u)
    return "0+1";
  if (m == 2u)
    return "1";
  if (m == 1u)
    return "0";
  return "-";
}

static int
cmd_kill (int argc, char* argv[])
{
  proc_reap_finished ();
  if (argc < 2)
    {
      shprintf ("  usage: kill <pid|name|all> [pid2|name2 ...]\n");
      return -1;
    }

  bool     target[kMaxProcs] = { false, false, false, false };
  unsigned matched           = 0u;

  for (int a = 1; a < argc; ++a)
    {
      const char* arg = argv[a];
      if (std::strcmp (arg, "all") == 0 || std::strcmp (arg, "ALL") == 0
          || std::strcmp (arg, "*") == 0)
        {
          for (unsigned i = 0u; i < kMaxProcs; ++i)
            if (s_procs[i].active && !target[i])
              {
                target[i] = true;
                matched++;
              }
        }
      else if (is_all_digits (arg))
        {
          uint32_t pid = static_cast<uint32_t> (std::strtoul (arg, nullptr, 10));
          for (unsigned i = 0u; i < kMaxProcs; ++i)
            if (s_procs[i].active && s_procs[i].pid == pid && !target[i])
              {
                target[i] = true;
                matched++;
              }
        }
      else
        {
          for (unsigned i = 0u; i < kMaxProcs; ++i)
            if (s_procs[i].active && proc_name_matches (s_procs[i].name, arg)
                && !target[i])
              {
                target[i] = true;
                matched++;
              }
        }
    }

  if (matched == 0u)
    {
      shprintf ("  kill: no matching running process\n");
      return -1;
    }

  for (unsigned i = 0u; i < kMaxProcs; ++i)
    if (target[i])
      {
        s_procs[i].stop_req = true;
        if (s_procs[i].is_arm)
          GUEST_BRIDGE->tasks[i].stop_req = 1u;
      }
  rv_fence ();

  for (;;)
    {
      bool all_done = true;
      for (unsigned i = 0u; i < kMaxProcs; ++i)
        if (target[i] && s_procs[i].active && !s_procs[i].done)
          all_done = false;
      if (all_done)
        break;
      sysclock.sleep_for (5);
    }

  bool all_ok = true;
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    {
      if (!target[i] || !s_procs[i].active)
        continue;
      uint32_t pid  = s_procs[i].pid;
      uint16_t asid = s_procs[i].space.asid;
      char     nm[16];
      std::snprintf (nm, sizeof (nm), "%s", s_procs[i].name);
      uint8_t cmask = 0u;
      int     rc    = proc_reap_slot (i, &cmask, true);
      if (rc < 0)
        all_ok = false;
      shprintf ("  killed [pid=%lu cpus=%-3s asid=%u] %-11s (exit 0x%x)\n",
                static_cast<unsigned long> (pid), cpu_mask_str (cmask),
                static_cast<unsigned> (asid), nm, static_cast<unsigned> (rc));
    }
  return all_ok ? 0 : -1;
}

static int
cmd_wait (void)
{
  bool all_ok = true;
  for (;;)
    {
      bool any_active = false;
      for (unsigned i = 0u; i < kMaxProcs; ++i)
        {
          if (!s_procs[i].active)
            continue;
          if (s_procs[i].done)
            {
              uint32_t pid  = s_procs[i].pid;
              uint16_t asid = s_procs[i].space.asid;
              char     nm[16];
              std::snprintf (nm, sizeof (nm), "%s", s_procs[i].name);
              uint8_t cmask = 0u;
              int     rc    = proc_reap_slot (i, &cmask);
              if (rc < 0)
                all_ok = false;
              shprintf ("  done   [pid=%lu cpus=%-3s asid=%u] %-11s (exit 0x%x)\n",
                        static_cast<unsigned long> (pid), cpu_mask_str (cmask),
                        static_cast<unsigned> (asid), nm,
                        static_cast<unsigned> (rc));
            }
          else
            any_active = true;
        }
      if (!any_active)
        break;
      if (uart0_poll_ctrl_c ())
        {
          shprintf ("^C (stopping waited apps...)\n");
          for (unsigned i = 0u; i < kMaxProcs; ++i)
            if (s_procs[i].active)
              {
                s_procs[i].stop_req = true;
                if (s_procs[i].is_arm)
                  GUEST_BRIDGE->tasks[i].stop_req = 1u;
              }
          rv_fence ();
        }
      sysclock.sleep_for (5);
    }
  return all_ok ? 0 : -1;
}

/* -------------------------------------------------------------------------
 * Shell commands
 * ------------------------------------------------------------------------- */

static void
ls_cb (const fat32_dirent_info_t* e, void*)
{
  shprintf ("  %-12s %8lu B  (clus %lu)\n", e->name,
            static_cast<unsigned long> (e->size),
            static_cast<unsigned long> (e->first_clus));
}

static void
cmd_free (void)
{
  proc_reap_finished ();
  tlb_stats_t    st;
  tlb_sd_stats_t sds;
  tlb_stats_get (&st);
  tlb_sd_stats_get (&sds);
  uint32_t total_f = FRAMES_KB >> 2;
  uint32_t used_f  = total_f - st.free_frames;

  shprintf ("  Memory       Total        Used        Free\n");
  shprintf ("  SRAM Pool  : %4lu KB    %4lu KB    %4lu KB  (%lu/%lu frames)\n",
            static_cast<unsigned long> (FRAMES_KB),
            static_cast<unsigned long> (used_f * 4u),
            static_cast<unsigned long> (st.free_frames * 4u),
            static_cast<unsigned long> (st.free_frames),
            static_cast<unsigned long> (total_f));
  shprintf ("  VRAM Win   :  256 MB   %4lu L2     256 MB  (2-level L1->PSRAM L2)\n",
            static_cast<unsigned long> (st.l2_in_use));
  shprintf ("  SD Swap    : %4lu MiB  %4lu KB   %4lu MiB  (SD %lu rd / %lu wr, %lu err)\n",
            static_cast<unsigned long> (st.max_swap_slots >> 8),
            static_cast<unsigned long> (st.used_swap_slots * 4u),
            static_cast<unsigned long> ((st.max_swap_slots - st.used_swap_slots) >> 8),
            static_cast<unsigned long> (sds.read_pages),
            static_cast<unsigned long> (sds.write_pages),
            static_cast<unsigned long> (sds.errors));
  shprintf ("  Soft-TLB   : hits=%lu misses=%lu shootdowns=%lu swaps(out=%lu in=%lu)\n",
            static_cast<unsigned long> (st.tlb_hits),
            static_cast<unsigned long> (st.tlb_misses),
            static_cast<unsigned long> (st.tlb_shootdowns),
            static_cast<unsigned long> (st.swap_outs),
            static_cast<unsigned long> (st.swap_ins));
}

static void
cmd_shm (int argc, char* argv[])
{
  if (argc >= 3 && std::strcmp (argv[1], "rm") == 0)
    {
      int r = tlb_shm_unlink (argv[2]);
      if (r == TLB_OK)
        shprintf ("  shm: unlinked '%s'\n", argv[2]);
      else
        shprintf ("  shm: '%s' not found\n", argv[2]);
      return;
    }
  if (argc >= 2 && std::strcmp (argv[1], "clear") == 0)
    {
      tlb_shm_info_t list[TLB_MAX_SHM];
      unsigned       n = tlb_shm_list (list, TLB_MAX_SHM);
      for (unsigned i = 0u; i < n; ++i)
        (void)tlb_shm_unlink (list[i].name);
      shprintf ("  shm: unlinked %u segment(s)\n", n);
      return;
    }

  uint32_t base = 0u, sz = 0u, used = 0u;
  tlb_shm_region_info (&base, &sz, &used);
  tlb_shm_info_t list[TLB_MAX_SHM];
  unsigned       n = tlb_shm_list (list, TLB_MAX_SHM);
  shprintf ("  IPC SHM Region: 0x%08lx - 0x%08lx (%lu KB total, %lu KB used)\n",
            static_cast<unsigned long> (base),
            static_cast<unsigned long> (base + sz - 1u),
            static_cast<unsigned long> (sz >> 10),
            static_cast<unsigned long> (used >> 10));
  if (n == 0u)
    {
      shprintf ("  (no active POSIX SHM segments)\n");
      return;
    }
  shprintf ("  %-16s  %-10s  %8s  %4s\n", "NAME", "VADDR", "SIZE", "REFS");
  for (unsigned i = 0u; i < n; ++i)
    shprintf ("  %-16s  0x%08lx  %5lu KB  %4lu\n", list[i].name,
              static_cast<unsigned long> (list[i].va),
              static_cast<unsigned long> (list[i].size >> 10),
              static_cast<unsigned long> (list[i].ref_count));
}

static void
cmd_ps (void)
{
  proc_reap_finished ();
  shprintf ("  PID  ARCH  TTY    TH  AFF  ASID  STATE   CMD\n");
  shprintf ("    0  RV32  root    1  %-3s     0  RUN     kernel/shell\n",
            g_core1_is_arm ? "0" : "0+1");
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    if (s_procs[i].active)
      {
        char tty_s[8];
        if (s_procs[i].tty_ch != 0u)
          std::snprintf (tty_s, sizeof (tty_s), "tty%u",
                         static_cast<unsigned> (s_procs[i].tty_ch));
        else
          std::snprintf (tty_s, sizeof (tty_s), "none");
        const char* arch_s = s_procs[i].is_arm ? "ARM" : "RV32";
        const char* aff_s
            = s_procs[i].is_arm ? "1" : (g_core1_is_arm ? "0" : "0+1");
        shprintf ("  %3lu  %-4s  %-5s   %u  %-3s  %4u  %-6s  %s\n",
                  static_cast<unsigned long> (s_procs[i].pid), arch_s, tty_s,
                  s_procs[i].worker_active ? 2u : 1u, aff_s,
                  static_cast<unsigned> (s_procs[i].space.asid),
                  s_procs[i].done ? "ZOMBIE" : "RUN", s_procs[i].name);
      }
}

static void
cmd_arch (void)
{
  uint32_t st = rp2350::reg (0x4012015Cu) & 3u;
  shprintf ("  ARCHSEL_STATUS : 0x%lx  (Core 0: %s | Core 1: %s)\n",
            static_cast<unsigned long> (st),
            (st & 1u) ? "Hazard3 RV32" : "ARM Cortex-M33",
            (st & 2u) ? "Hazard3 RV32" : "ARM Cortex-M33");
  shprintf ("  Hetero Mode    : %s | ARM active=%u | hot-switches=%lu | ARM vmem traps=%lu\n",
            g_core1_is_arm ? "RISC-V+ARM (Core0=Hazard3, Core1=ARM)"
                           : "RISC-V+RISC-V SMP (2x Hazard3 RV32)",
            g_arm_active_count, static_cast<unsigned long> (g_arm_total_switches),
            g_core1_is_arm ? static_cast<unsigned long> (GUEST_BRIDGE->fault_count)
                           : 0ul);
}

/* -------------------------------------------------------------------------
 * UART0 raw helpers & CRC32-verified host<->RP2350 file transfer (rx / tx)
 * ------------------------------------------------------------------------- */

static uint8_t s_xfer_buf[16384];

static int
shell_rx_pop (void)
{
  s_rx_mtx.lock ();
  uart0_rx_pump_l ();
  int ret = -1;
  if (s_shell_rx_tail != s_shell_rx_head)
    {
      ret             = static_cast<int> (s_shell_rx[s_shell_rx_tail]);
      s_shell_rx_tail = static_cast<uint8_t> ((s_shell_rx_tail + 1u)
                                              & (kRxRingSize - 1u));
    }
  s_rx_mtx.unlock ();
  return ret;
}

static char
uart0_getc (void)
{
  for (;;)
    {
      int c = shell_rx_pop ();
      if (c >= 0)
        return static_cast<char> (c);
      this_thread::yield ();
    }
}

#if INTERACTIVE_SHELL
static char
uart0_getc_shell (void)
{
  for (;;)
    {
      int c = shell_rx_pop ();
      if (c >= 0)
        return static_cast<char> (c);
      proc_reap_finished ();
      sysclock.sleep_for (2);
    }
}
#endif

static uint32_t
crc32_ieee (const uint8_t* data, uint32_t len)
{
  uint32_t c = 0xFFFFFFFFu;
  for (uint32_t i = 0u; i < len; ++i)
    {
      c ^= data[i];
      for (int b = 0; b < 8; ++b)
        c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
    }
  return ~c;
}

static int
hex_nibble (char ch)
{
  if (ch >= '0' && ch <= '9')
    return ch - '0';
  if (ch >= 'a' && ch <= 'f')
    return 10 + (ch - 'a');
  if (ch >= 'A' && ch <= 'F')
    return 10 + (ch - 'A');
  return -1;
}

static bool
parse_hex_u32 (const char* s, uint32_t* out)
{
  uint32_t v = 0u;
  int      n = 0;
  while (*s)
    {
      int d = hex_nibble (*s++);
      if (d < 0)
        return false;
      v = (v << 4) | static_cast<uint32_t> (d);
      n++;
    }
  if (n == 0 || n > 8)
    return false;
  *out = v;
  return true;
}

static unsigned
uart0_read_raw_line (char* out, unsigned max_len)
{
  unsigned pos = 0u;
  for (;;)
    {
      char c = uart0_getc ();
      if (c == '\r' || c == '\n')
        {
          if (pos == 0u)
            continue;
          out[pos] = '\0';
          return pos;
        }
      if (pos + 1u < max_len)
        out[pos++] = c;
    }
}

static int
cmd_rx (const char* fname, uint32_t expected_size)
{
  if (expected_size == 0u || expected_size > sizeof (s_xfer_buf))
    {
      aprintf ("RX_ERR bad size %lu (max %u)\n",
               static_cast<unsigned long> (expected_size),
               static_cast<unsigned> (sizeof (s_xfer_buf)));
      return -1;
    }
  aprintf ("RX_READY %lu\n", static_cast<unsigned long> (expected_size));

  char     line[200];
  uint8_t  chunk[64];
  uint32_t got = 0u;

  for (;;)
    {
      (void)uart0_read_raw_line (line, sizeof (line));
      if (line[0] == 'A')
        {
          aprintf ("RX_ABORT\n");
          return -1;
        }
      if (line[0] == 'D' && line[1] == ' ')
        {
          char* hex_str = line + 2;
          char* sp      = std::strchr (hex_str, ' ');
          if (!sp)
            {
              aprintf ("NAK\n");
              continue;
            }
          *sp++           = '\0';
          uint32_t hlen   = static_cast<uint32_t> (std::strlen (hex_str));
          uint32_t crc_rx = 0u;
          if ((hlen & 1u) != 0u || (hlen >> 1) > sizeof (chunk)
              || !parse_hex_u32 (sp, &crc_rx))
            {
              aprintf ("NAK\n");
              continue;
            }
          uint32_t clen = hlen >> 1;
          bool     ok   = true;
          for (uint32_t i = 0u; i < clen; ++i)
            {
              int hi = hex_nibble (hex_str[2u * i]);
              int lo = hex_nibble (hex_str[2u * i + 1u]);
              if (hi < 0 || lo < 0)
                {
                  ok = false;
                  break;
                }
              chunk[i] = static_cast<uint8_t> ((hi << 4) | lo);
            }
          if (!ok || crc32_ieee (chunk, clen) != crc_rx
              || got + clen > expected_size)
            {
              aprintf ("NAK\n");
              continue;
            }
          std::memcpy (s_xfer_buf + got, chunk, clen);
          got += clen;
          aprintf ("OK\n");
          continue;
        }
      if (line[0] == 'E' && line[1] == ' ')
        {
          uint32_t full_crc = 0u;
          if (!parse_hex_u32 (line + 2, &full_crc) || got != expected_size)
            {
              aprintf ("RX_ERR size mismatch %lu/%lu\n",
                       static_cast<unsigned long> (got),
                       static_cast<unsigned long> (expected_size));
              return -2;
            }
          uint32_t calc = crc32_ieee (s_xfer_buf, got);
          if (calc != full_crc)
            {
              aprintf ("RX_ERR crc mismatch 0x%08lx != 0x%08lx\n",
                       static_cast<unsigned long> (calc),
                       static_cast<unsigned long> (full_crc));
              return -3;
            }
          int wr = fat32_write_file (&g_fs, fname, s_xfer_buf, got);
          if (wr != 0)
            {
              aprintf ("RX_ERR fat32 write failed (%d)\n", wr);
              return -4;
            }
          aprintf ("RX_OK %s %lu 0x%08lx\n", fname,
                   static_cast<unsigned long> (got),
                   static_cast<unsigned long> (calc));
          return 0;
        }
      aprintf ("NAK\n");
    }
}

static int
cmd_tx (const char* fname)
{
  uint32_t flen = 0u;
  if (fat32_read_file (&g_fs, fname, s_xfer_buf, sizeof (s_xfer_buf), &flen)
      != 0)
    {
      aprintf ("TX_ERR cannot open '%s'\n", fname);
      return -1;
    }
  uint32_t full_crc = crc32_ieee (s_xfer_buf, flen);
  aprintf ("TX_BEGIN %lu %08lx\n", static_cast<unsigned long> (flen),
           static_cast<unsigned long> (full_crc));

  static const char kHex[] = "0123456789abcdef";
  char              hbuf[129];
  uint32_t          off = 0u;
  while (off < flen)
    {
      uint32_t clen = flen - off;
      if (clen > 64u)
        clen = 64u;
      for (uint32_t i = 0u; i < clen; ++i)
        {
          uint8_t b         = s_xfer_buf[off + i];
          hbuf[2u * i]      = kHex[b >> 4];
          hbuf[2u * i + 1u] = kHex[b & 0x0Fu];
        }
      hbuf[2u * clen] = '\0';
      uint32_t ccrc   = crc32_ieee (s_xfer_buf + off, clen);
      aprintf ("D %s %08lx\n", hbuf, static_cast<unsigned long> (ccrc));
      off += clen;
    }
  aprintf ("TX_END\n");
  return 0;
}

static int
run_shell_cmd (const char* line, bool echo_prompt = true)
{
  if (echo_prompt)
    shprintf ("rp2350-rv:/# %s\n", line);

  char buf[128];
  std::snprintf (buf, sizeof (buf), "%s", line);

  char* argv[8];
  int   argc = 0;
  char* tok  = std::strtok (buf, " \t\r\n");
  while (tok && argc < 8)
    {
      argv[argc++] = tok;
      tok          = std::strtok (nullptr, " \t\r\n");
    }
  if (argc == 0)
    return 0;

  if (std::strcmp (argv[0], "help") == 0)
    {
      shprintf ("  Commands: uname, arch, ls, cat <f>, write <f> <txt>, rm <f>, echo <txt>,\n"
                "            rx <f> <sz>, tx <f>, free, ps, shm [rm <n>|clear],\n"
                "            exec <bin>, spawn <b1> [b2..b4], kill <pid|name|all> [...],\n"
                "            wait, mux [on|off], vtest, exit\n");
      return 0;
    }
  if (std::strcmp (argv[0], "arch") == 0)
    {
      cmd_arch ();
      return 0;
    }
  if (std::strcmp (argv[0], "shm") == 0)
    {
      cmd_shm (argc, argv);
      return 0;
    }
  if (std::strcmp (argv[0], "mux") == 0)
    {
      if (argc >= 2 && std::strcmp (argv[1], "on") == 0)
        {
          g_mux_mode = true;
          shprintf ("  mux: ON (ch0=root, ch1..8=dynamic per-app PTYs)\n");
          return 0;
        }
      if (argc >= 2 && std::strcmp (argv[1], "off") == 0)
        {
          g_mux_mode = false;
          shprintf ("  mux: OFF (plain UART0)\n");
          return 0;
        }
      shprintf ("  mux: %s (usage: mux on | mux off)\n",
                g_mux_mode ? "ON" : "OFF");
      return 0;
    }
  if (std::strcmp (argv[0], "echo") == 0)
    {
      const char* text = (argc >= 2) ? std::strstr (line, argv[1]) : "";
      shprintf ("  %s\n", text ? text : "");
      return 0;
    }
  if (std::strcmp (argv[0], "uname") == 0)
    {
      shprintf ("  RP2350-UnixMixt 0.3.0 %s %uMHz "
                "(µOS++ IIIe RV32 + libtlb_smmu_rv.a + FAT32 + PTY-Mux + Auto RV32/ARM)\n",
                g_core1_is_arm ? "hazard3-rv32+cortex-m33" : "hazard3-rv32 2-core SMP",
                static_cast<unsigned> (app_cpu_hz () / 1000000u));
      return 0;
    }
  if (std::strcmp (argv[0], "ls") == 0)
    {
      int n = fat32_list_root (&g_fs, ls_cb, nullptr);
      shprintf ("  (%d entries on %lu MiB FAT32 Partition 1)\n", n,
                static_cast<unsigned long> (g_fs.part_sectors / 2048u));
      return (n >= 0) ? 0 : -1;
    }
  if (std::strcmp (argv[0], "cat") == 0 && argc >= 2)
    {
      char     tmp[256];
      uint32_t got = 0u;
      if (fat32_read_file (&g_fs, argv[1], tmp, sizeof (tmp) - 1u, &got) != 0)
        {
          shprintf ("  cat: cannot open '%s'\n", argv[1]);
          return -1;
        }
      tmp[got] = '\0';
      shprintf ("  %s", tmp);
      if (got == 0u || tmp[got - 1u] != '\n')
        shprintf ("\n");
      return 0;
    }
  if (std::strcmp (argv[0], "write") == 0 && argc >= 3)
    {
      const char* text = std::strstr (line, argv[2]);
      if (!text)
        text = argv[2];
      int r = fat32_write_file (&g_fs, argv[1], text,
                                static_cast<uint32_t> (std::strlen (text)));
      if (r == 0)
        shprintf ("  wrote %u bytes to /%s\n",
                  static_cast<unsigned> (std::strlen (text)), argv[1]);
      return r;
    }
  if (std::strcmp (argv[0], "rm") == 0 && argc >= 2)
    {
      int r = fat32_remove_file (&g_fs, argv[1]);
      if (r == 0)
        shprintf ("  removed /%s\n", argv[1]);
      return r;
    }
  if (std::strcmp (argv[0], "free") == 0)
    {
      cmd_free ();
      return 0;
    }
  if (std::strcmp (argv[0], "ps") == 0)
    {
      cmd_ps ();
      return 0;
    }
  if (std::strcmp (argv[0], "kill") == 0)
    return cmd_kill (argc, argv);
  if (std::strcmp (argv[0], "wait") == 0)
    return cmd_wait ();
  if (std::strcmp (argv[0], "exec") == 0 && argc >= 2)
    {
      int slot = proc_find_free_slot ();
      if (slot < 0)
        {
          shprintf ("  exec: all %u process slots busy (use 'ps' / 'kill')\n",
                    kMaxProcs);
          return -1;
        }
      if (proc_spawn (static_cast<unsigned> (slot), argv[1], 0x42u) != 0)
        return -1;
      shprintf ("  started [pid=%lu arch=%s asid=%u] '%s' (running in background; 'kill %lu' to stop)\n",
                static_cast<unsigned long> (s_procs[slot].pid),
                s_procs[slot].is_arm ? "ARM" : "RV32",
                static_cast<unsigned> (s_procs[slot].space.asid), argv[1],
                static_cast<unsigned long> (s_procs[slot].pid));
      return 0;
    }
  if (std::strcmp (argv[0], "spawn") == 0 && argc >= 2)
    {
      unsigned n        = static_cast<unsigned> (argc - 1);
      unsigned launched = 0u;
      for (unsigned i = 0u; i < n; ++i)
        {
          int slot = proc_find_free_slot ();
          if (slot < 0)
            {
              shprintf ("  spawn: all %u process slots busy after %u started\n",
                        kMaxProcs, launched);
              return (launched > 0u) ? 0 : -1;
            }
          if (proc_spawn (static_cast<unsigned> (slot), argv[1u + i],
                          0x101u * (i + 1u))
              != 0)
            return -1;
          shprintf ("  started [pid=%lu arch=%s asid=%u] '%s'\n",
                    static_cast<unsigned long> (s_procs[slot].pid),
                    s_procs[slot].is_arm ? "ARM" : "RV32",
                    static_cast<unsigned> (s_procs[slot].space.asid),
                    argv[1u + i]);
          launched++;
        }
      shprintf ("  spawned %u app(s) in background (use 'ps' or 'kill <pid|name|all>')\n",
                launched);
      return 0;
    }
  if (std::strcmp (argv[0], "rx") == 0 && argc >= 3)
    {
      uint32_t sz = static_cast<uint32_t> (std::strtoul (argv[2], nullptr, 10));
      return cmd_rx (argv[1], sz);
    }
  if (std::strcmp (argv[0], "tx") == 0 && argc >= 2)
    return cmd_tx (argv[1]);
  if (std::strcmp (argv[0], "vtest") == 0)
    {
      constexpr size_t kN = 4u << 20;
      uint32_t*        a  = new uint32_t[kN];
      if (!a)
        return -1;
      a[0]      = 0x12345678u;
      a[kN - 1] = 0x9ABCDEF0u;
      bool ok   = (a[0] == 0x12345678u && a[kN - 1] == 0x9ABCDEF0u);
      delete[] a;

      g_kbuf_vram[0]              = 0x55AA1234u;
      g_kbuf_vram[(4u << 20) - 1] = 0xAA554321u;
      ok = ok && (g_kbuf_vram[0] == 0x55AA1234u)
           && (g_kbuf_vram[(4u << 20) - 1] == 0xAA554321u);
      tlb_madvise (g_kbuf_vram, sizeof (g_kbuf_vram), TLB_MADV_DONTNEED);
      shprintf ("  vtest: 16 MiB new uint32_t[4M]/delete[] + 16 MiB .vram_bss: %s\n",
                ok ? "OK" : "FAIL");
      return ok ? 0 : -1;
    }

  shprintf ("  unknown command '%s' (try 'help')\n", argv[0]);
  return -1;
}

#if INTERACTIVE_SHELL
static void
redraw_line (const char* line, unsigned len, unsigned cursor)
{
  char     buf[160];
  unsigned pos = static_cast<unsigned> (
      std::snprintf (buf, sizeof (buf), "\r\x1b[Krp2350-rv:/# "));
  for (unsigned i = 0u; i < len && pos + 16u < sizeof (buf); ++i)
    buf[pos++] = line[i];
  if (cursor < len && pos + 16u < sizeof (buf))
    pos += static_cast<unsigned> (
        std::snprintf (buf + pos, sizeof (buf) - pos, "\x1b[%uD", len - cursor));
  buf[pos] = '\0';
  mux_emit (0u, buf);
}

static void
interactive_uart_loop (void)
{
  constexpr uint32_t kUart0Dr = 0x40070000u;
  constexpr uint32_t kUart0Fr = 0x40070018u;
  constexpr uint32_t kFrRxfe  = 1u << 4;
  constexpr unsigned kHistMax = 16u;
  constexpr unsigned kLineMax = 118u;

  static char hist[kHistMax][kLineMax + 1u];
  unsigned    hist_count = 0u;

  while ((rp2350::reg (kUart0Fr) & kFrRxfe) == 0u)
    {
      uint32_t sink = rp2350::reg (kUart0Dr);
      (void)sink;
    }

  shprintf ("\nInteractive RISC-V Root shell ready on UART0 (115200 8N1). Type 'help'.\n");
  char line[kLineMax + 1u];

  for (;;)
    {
      unsigned len      = 0u;
      unsigned cursor   = 0u;
      int      hist_pos = static_cast<int> (hist_count);
      line[0]           = '\0';
      shprintf ("rp2350-rv:/# ");

      for (;;)
        {
          char c = uart0_getc_shell ();

          if (c == '\r' || c == '\n')
            {
              shprintf ("\n");
              line[len] = '\0';
              break;
            }
          if (c == 0x03)
            {
              shprintf ("^C\n");
              len     = 0u;
              cursor  = 0u;
              line[0] = '\0';
              break;
            }
          if (c == 0x0C)
            {
              shprintf ("\x1b[2J\x1b[H");
              redraw_line (line, len, cursor);
              continue;
            }
          if (c == 0x01)
            {
              if (cursor > 0u)
                {
                  shprintf ("\x1b[%uD", cursor);
                  cursor = 0u;
                }
              continue;
            }
          if (c == 0x05)
            {
              if (cursor < len)
                {
                  shprintf ("\x1b[%uC", len - cursor);
                  cursor = len;
                }
              continue;
            }
          if (c == 0x08 || c == 0x7F)
            {
              if (cursor > 0u)
                {
                  std::memmove (&line[cursor - 1u], &line[cursor], len - cursor);
                  cursor--;
                  len--;
                  line[len] = '\0';
                  redraw_line (line, len, cursor);
                }
              continue;
            }
          if (c == 0x1B)
            {
              char c1 = uart0_getc ();
              if (c1 == '[' || c1 == 'O')
                {
                  char c2 = uart0_getc ();
                  if (c2 == 'D' && cursor > 0u)
                    {
                      cursor--;
                      shprintf ("\x1b[D");
                    }
                  else if (c2 == 'C' && cursor < len)
                    {
                      cursor++;
                      shprintf ("\x1b[C");
                    }
                  else if (c2 == 'A')
                    {
                      int min_h = (hist_count > kHistMax)
                                      ? static_cast<int> (hist_count - kHistMax)
                                      : 0;
                      if (hist_count > 0u && hist_pos > min_h)
                        {
                          hist_pos--;
                          unsigned idx = static_cast<unsigned> (hist_pos) % kHistMax;
                          std::snprintf (line, sizeof (line), "%s", hist[idx]);
                          len    = static_cast<unsigned> (std::strlen (line));
                          cursor = len;
                          redraw_line (line, len, cursor);
                        }
                    }
                  else if (c2 == 'B')
                    {
                      if (hist_pos < static_cast<int> (hist_count))
                        {
                          hist_pos++;
                          if (hist_pos == static_cast<int> (hist_count))
                            {
                              line[0] = '\0';
                              len     = 0u;
                            }
                          else
                            {
                              unsigned idx = static_cast<unsigned> (hist_pos) % kHistMax;
                              std::snprintf (line, sizeof (line), "%s", hist[idx]);
                              len = static_cast<unsigned> (std::strlen (line));
                            }
                          cursor = len;
                          redraw_line (line, len, cursor);
                        }
                    }
                  else if (c2 == '3')
                    {
                      char c3 = uart0_getc ();
                      if (c3 == '~' && cursor < len)
                        {
                          std::memmove (&line[cursor], &line[cursor + 1u],
                                        len - cursor - 1u);
                          len--;
                          line[len] = '\0';
                          redraw_line (line, len, cursor);
                        }
                    }
                }
              continue;
            }
          if (c >= 0x20 && c < 0x7F && len < kLineMax)
            {
              if (cursor == len)
                {
                  line[len++] = c;
                  cursor      = len;
                  line[len]   = '\0';
                  shprintf ("%c", c);
                }
              else
                {
                  std::memmove (&line[cursor + 1u], &line[cursor], len - cursor);
                  line[cursor++] = c;
                  len++;
                  line[len] = '\0';
                  redraw_line (line, len, cursor);
                }
            }
        }

      if (len > 0u)
        {
          if (std::strcmp (line, "exit") == 0 || std::strcmp (line, "quit") == 0)
            {
              shprintf ("  bye! (shell exiting)\n");
              g_mux_mode = false;
              for (;;)
                {
                  char c = uart0_getc ();
                  if (c == '\r' || c == '\n')
                    break;
                }
              continue;
            }
          bool dup = (hist_count > 0u)
                     && (std::strcmp (hist[(hist_count - 1u) % kHistMax], line)
                         == 0);
          if (!dup)
            {
              std::snprintf (hist[hist_count % kHistMax], kLineMax + 1u, "%s",
                             line);
              hist_count++;
            }
          (void)run_shell_cmd (line, false);
        }
    }
}
#endif

/* -------------------------------------------------------------------------
 * os_main (Option 1C: Hazard3 RISC-V Root Kernel!)
 * ------------------------------------------------------------------------- */

int
os_main (int argc, char* argv[])
{
  (void)argc;
  (void)argv;
#if INTERACTIVE_SHELL
  tlb_uos_set_semihosting (false);
#endif

  aprintf ("\n================================================================\n");
  aprintf ("  RP2350-UnixMixt (Option 1C): Native 250 MHz RISC-V Root OS\n");
  aprintf ("  µOS++ IIIe RV32 SMP + libtlb_smmu_rv.a + Auto Hazard3<->ARM\n");
  aprintf ("================================================================\n");

  g_shell_thread = os::rtos::scheduler::current_thread_[port_cpu_id ()];

  /* Initialize PSRAM (QMI direct mode), 1 GB microSD swap, and PMP on Core 0
   * BEFORE launching Core 1 so Core 1 is never fetching from XIP Flash while
   * QMI enters direct mode during psram::init()! */
  tlb_uos_cfg_t cfg;
  std::memset (&cfg, 0, sizeof (cfg));
  cfg.frames                = s_frames;
  cfg.nframes               = FRAMES_KB >> 2;
  cfg.swap_kind             = TLB_SWAP_SDCARD;
  cfg.clean_sd_swap         = true;
  cfg.malloc_vram_threshold = 8192u;

  tlb_sd_info_t sd;
  int           rc = tlb_uos_smp_init (&cfg, &sd);
  check (rc == TLB_OK, "tlb_uos_smp_init (RV32 PMP + 256 MB VRAM + 1 GB SD swap)");
  if (rc != TLB_OK)
    {
      aprintf ("FATAL: tlb_uos_smp_init failed (%d)\nRESULT: FAIL\n", rc);
      app_exit (1);
    }

  tlb_uos_smp_launch_core1 ();

  {
    thread::attributes attr  = thread::initializer;
    attr.th_stack_address    = s_arm_proxy_stack;
    attr.th_stack_size_bytes = sizeof (s_arm_proxy_stack);
    g_arm_proxy_thread       = new thread ("arm-proxy", arm_proxy_func, nullptr, attr);
    g_arm_proxy_thread->cpu_affinity (0x1u);
  }

  rc = fat32_mount (&g_fs);
  check (rc == 0, "mount FAT32 Partition 1");
  if (rc != 0)
    {
      aprintf ("FATAL: fat32_mount failed (%d)\nRESULT: FAIL\n", rc);
      app_exit (1);
    }
  aprintf ("Mounted / (FAT32 Part 1, %lu MiB, %lu sec/clus) + swap (Part 2, %lu MiB)\n",
           static_cast<unsigned long> (g_fs.part_sectors / 2048u),
           static_cast<unsigned long> (g_fs.secs_per_clus),
           static_cast<unsigned long> (sd.swap_bytes >> 20));

  /* Install all ARM & RISC-V PIC apps onto FAT32 Partition 1. */
  check (fat32_write_file (&g_fs, "HELLO.BIN", g_seed_hello_bin,
                           sizeof (g_seed_hello_bin)) == 0,
         "install /HELLO.BIN (ARM)");
  check (fat32_write_file (&g_fs, "VMEM.BIN", g_seed_vmem_bin,
                           sizeof (g_seed_vmem_bin)) == 0,
         "install /VMEM.BIN (ARM)");
  check (fat32_write_file (&g_fs, "SMPAPP.BIN", g_seed_smpapp_bin,
                           sizeof (g_seed_smpapp_bin)) == 0,
         "install /SMPAPP.BIN (ARM)");
  check (fat32_write_file (&g_fs, "PROD.BIN", g_seed_prod_bin,
                           sizeof (g_seed_prod_bin)) == 0,
         "install /PROD.BIN (ARM)");
  check (fat32_write_file (&g_fs, "CONS.BIN", g_seed_cons_bin,
                           sizeof (g_seed_cons_bin)) == 0,
         "install /CONS.BIN (ARM)");
  check (fat32_write_file (&g_fs, "QUIET.BIN", g_seed_quiet_bin,
                           sizeof (g_seed_quiet_bin)) == 0,
         "install /QUIET.BIN (ARM)");
  check (fat32_write_file (&g_fs, "CASE.BIN", g_seed_case_bin,
                           sizeof (g_seed_case_bin)) == 0,
         "install /CASE.BIN (ARM)");
  check (fat32_write_file (&g_fs, "H-RV.BIN", g_seed_hello_rv_bin,
                           sizeof (g_seed_hello_rv_bin)) == 0,
         "install /H-RV.BIN (RV32)");
  check (fat32_write_file (&g_fs, "PROD-RV.BIN", g_seed_prod_rv_bin,
                           sizeof (g_seed_prod_rv_bin)) == 0,
         "install /PROD-RV.BIN (RV32)");
  check (fat32_write_file (&g_fs, "CONS-RV.BIN", g_seed_cons_rv_bin,
                           sizeof (g_seed_cons_rv_bin)) == 0,
         "install /CONS-RV.BIN (RV32)");
  check (fat32_write_file (&g_fs, "CASE-RV.BIN", g_seed_case_rv_bin,
                           sizeof (g_seed_case_rv_bin)) == 0,
         "install /CASE-RV.BIN (RV32)");
  check (fat32_write_file (&g_fs, "VMEM-RV.BIN", g_seed_vmem_rv_bin,
                           sizeof (g_seed_vmem_rv_bin)) == 0,
         "install /VMEM-RV.BIN (RV32)");
  check (fat32_write_file (&g_fs, "SMP-RV.BIN", g_seed_smpapp_rv_bin,
                           sizeof (g_seed_smpapp_rv_bin)) == 0,
         "install /SMP-RV.BIN (RV32 multi-threaded SMP!)");
  aprintf ("Installed RV32 apps: H-RV, PROD-RV, CONS-RV, CASE-RV, VMEM-RV, SMP-RV (%u B)\n",
           static_cast<unsigned> (sizeof (g_seed_smpapp_rv_bin)));
  aprintf ("Installed ARM apps : HELLO, VMEM, SMPAPP, PROD, CONS, QUIET, CASE | arm_sup (%u B)\n\n",
           static_cast<unsigned> (sizeof (g_seed_arm_sup_bin)));

  /* 1. Native 2x Hazard3 RISC-V SMP tests (unpinned AFF=0+1!) */
  check (run_shell_cmd ("uname") == 0, "cmd: uname");
  check (run_shell_cmd ("arch") == 0, "cmd: arch (2x Hazard3 RV32 SMP, 0x3)");
  check (run_shell_cmd ("exec H-RV.BIN") == 0, "rv-smp: exec H-RV.BIN");
  check (run_shell_cmd ("wait") == 0, "rv-smp: wait H-RV.BIN");
  check (run_shell_cmd ("cat HELLORV.LOG") == 0, "rv-smp: cat /HELLORV.LOG");

  check (run_shell_cmd ("exec SMP-RV.BIN") == 0,
         "rv-smp: exec SMP-RV.BIN (2-thread native Hazard3 SMP!)");
  sysclock.sleep_for (350);
  check (run_shell_cmd ("ps") == 0, "rv-smp: ps (SMP-RV.BIN AFF=0+1 live!)");
  check (run_shell_cmd ("kill SMP-RV.BIN") == 0, "rv-smp: kill SMP-RV.BIN");

  /* 2. Auto-switch Core 1: Hazard3 RV32 -> ARM Cortex-M33 (ARCHSEL=0x1) -> RV32! */
  check (run_shell_cmd ("exec HELLO.BIN") == 0,
         "hetero-1c: exec ARM HELLO.BIN (auto RV32->ARM hot-switch!)");
  check (run_shell_cmd ("wait") == 0,
         "hetero-1c: wait HELLO.BIN (auto-restores Core 1 -> Hazard3 SMP!)");
  check (run_shell_cmd ("cat HELLO.LOG") == 0,
         "hetero-1c: cat /HELLO.LOG (written by ARM guest on Core 1!)");

  /* 3. Cross-ISA POSIX SHM IPC: RV32 PROD-RV -> 0x6FF00000 -> ARM CONS! */
  check (run_shell_cmd ("spawn PROD-RV.BIN CONS.BIN") == 0,
         "hetero-1c: spawn RV32 PROD-RV + ARM CONS (RV32->ARM SHM IPC!)");
  sysclock.sleep_for (450);
  check (run_shell_cmd ("arch") == 0, "hetero-1c: arch (Core 0=RV32, Core 1=ARM)");
  check (run_shell_cmd ("shm") == 0, "hetero-1c: shm (ipc0 shared RV32<->ARM)");
  check (run_shell_cmd ("kill all") == 0, "hetero-1c: kill PROD-RV + CONS");
  check (run_shell_cmd ("shm rm ipc0") == 0, "hetero-1c: shm rm ipc0");

  /* 4. Reverse cross-ISA IPC + 4-app mix: 2x RV32 (Core 0) + 2x ARM (Core 1)! */
  check (run_shell_cmd ("spawn PROD.BIN CONS-RV.BIN CASE-RV.BIN VMEM.BIN") == 0,
         "hetero-1c: 4-app mixed spawn (2x RV32 on Core 0 + 2x ARM on Core 1!)");
  sysclock.sleep_for (500);
  proc_inject_rx_str ("CASE-RV.BIN", "RvRoot+Arm!\r");
  sysclock.sleep_for (100);
  check (run_shell_cmd ("ps") == 0, "hetero-1c: ps (2x RV32 + 2x ARM live!)");
  check (run_shell_cmd ("kill all") == 0,
         "hetero-1c: kill all (stops 2x RV32 + 2x ARM & restores 2x RV32 SMP!)");
  check (run_shell_cmd ("shm rm ipc0") == 0, "hetero-1c: shm rm ipc0 after 4-app");
  check (run_shell_cmd ("arch") == 0, "hetero-1c: arch (back to 2x Hazard3 SMP!)");

  /* 5. Prove Core 1 is 100% back in full 2-core Hazard3 RISC-V SMP mode! */
  check (run_shell_cmd ("exec SMP-RV.BIN") == 0,
         "hetero-1c: post-switchback exec SMP-RV.BIN (proves 2x RV32 SMP!)");
  sysclock.sleep_for (350);
  check (run_shell_cmd ("kill SMP-RV.BIN") == 0,
         "hetero-1c: kill SMP-RV.BIN after RV32 SMP switchback");
  check (g_arm_total_switches >= 6u && !g_core1_is_arm,
         "hetero-1c: 6+ live RV32<->ARM hot-switches completed cleanly");

  check (run_shell_cmd ("vtest") == 0,
         "cmd: vtest (16 MiB new[]/delete[] + 16 MiB .vram_bss on RV32)");
  check (run_shell_cmd ("free") == 0, "cmd: free");

  tlb_stats_t    st;
  tlb_sd_stats_t sds;
  tlb_stats_get (&st);
  tlb_sd_stats_get (&sds);
  check (sds.errors == 0u, "zero microSD I/O errors across FAT32 + swap");
  check (st.free_frames == (FRAMES_KB >> 2), "zero leaked SRAM frames");
  check (st.swap_outs > 0u && st.swap_ins > 0u,
         "live microSD swap exercised alongside FAT32");

  aprintf ("\nTotals: checks %d pass / %d fail | SD %lu rd / %lu wr (%lu err) | frames %lu/%lu free\n",
           s_pass, s_fail, static_cast<unsigned long> (sds.read_pages),
           static_cast<unsigned long> (sds.write_pages),
           static_cast<unsigned long> (sds.errors),
           static_cast<unsigned long> (st.free_frames),
           static_cast<unsigned long> (FRAMES_KB >> 2));
  aprintf ("RESULT: %s\n", (s_fail == 0) ? "PASS" : "FAIL");

#if INTERACTIVE_SHELL
  interactive_uart_loop ();
#else
  app_exit (s_fail == 0 ? 0 : 1);
#endif
  return 0;
}
