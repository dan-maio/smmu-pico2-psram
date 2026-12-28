/*
 * rv_sup.c - Tiny Native Hazard3 RISC-V Core 1 Supervisor for RP2350-UnixLite.
 *
 * Provides:
 *   1. RV32I + RV32C + RV32A (Load/Store/LR/SC/AMO) trap emulator for the
 *      256 MB virtual window (0x60000000 - 0x6FFFFFFF) backed by Core 0's
 *      libtlb_smmu.a (private 256 MB ASIDs + 1 GB microSD swap + 1 MB POSIX SHM!)
 *   2. Lightweight cooperative round-robin scheduler supporting the
 *      configured guest task slots (guest_max_tasks; up to 11 in the 1 KB
 *      mailbox) for simultaneous RISC-V userland apps on Core 1.
 *   3. Native RISC-V unix_api_t syscall table forwarding syscalls over the
 *      shared SRAM RPC mailbox (0x2007F000) to Core 0.
 *   4. The C and C++ runtime of RISC-V .ELF guests (rv_rt.c).
 */

#include "../unix_abi.h"
#include "rv_bridge.h"

#include <tlb_smmu/rv_decode.h>

#include <stdint.h>
#include <string.h>

extern void rv_ctx_switch (uint32_t** old_sp, uint32_t* new_sp);
extern void rv_task_trampoline (void);

/* RP2350 shared 1 MHz microsecond timer (TIMER0_TIMELR, readable directly!). */
static inline uint32_t
timer_us (void)
{
  return *(volatile uint32_t*)0x400B0028u;
}

static uint32_t* g_sched_sp = 0;
static uint32_t* g_task_sp[RV_MAX_TASKS];
static uint32_t  g_task_wake_us[RV_MAX_TASKS];
static uint8_t   g_task_sleeping[RV_MAX_TASKS];
static uint8_t   g_task_live[RV_MAX_TASKS];
uint32_t         g_cur_slot = 0u; /* the running task (rv_rt.c) */

void rv_rt_init (void);
int  rv_rt_gate (uint32_t pc); /* rv_rt.c: user mode */
int  rv_rt_data (uint32_t va);
int  rv_rt_rgn (uint32_t va, uint32_t* lo, uint32_t* hi);
void rv_task_exit (uint32_t slot, int32_t rc); /* rv_rt.c: atexit, destructors, then rv_task_finish */
void rv_rt_task_drop (uint32_t slot);

/* Synchronous RPC call from Core 1 (Hazard3) to Core 0 (ARM proxy thread);
 * also rv_rt.c's (the apps' atomics on the VMEM window). */
int32_t
rv_rpc (uint32_t op, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
        uint32_t* out_val)
{
  rv_bridge_t* b = RV_BRIDGE;
  b->rpc_slot    = g_cur_slot;
  b->rpc_op      = op;
  b->rpc_a0      = a0;
  b->rpc_a1      = a1;
  b->rpc_a2      = a2;
  b->rpc_a3      = a3;
  __asm__ volatile ("fence w,w" ::: "memory");
  uint32_t seq   = b->rpc_req_seq + 1u;
  b->rpc_req_seq = seq;
  /* No way out on sup_halt_req: a flash write's park (a temporary halt)
   * waits for this call to end, and Core 0's proxy answers every request.
   * Failing the call here would fail the trapped access and kill the app.
   * (When Core 0 takes Core 1 back for good, it resets it.) */
  while (b->rpc_ack_seq != seq)
    {
      /* A flash write on Core 0 parks Core 1 while XIP is off. If the RPC
       * itself needs that write (flash_map of a new data file), this task is
       * waiting inside the supervisor's SRAM loop, not in rv_sup_main: park
       * here until Core 0 clears the request, then resume waiting for ack. */
      if (b->sup_halt_req)
        {
          __asm__ volatile ("fence w,w" ::: "memory");
          b->sup_halted = 1u;
          while (b->sup_halt_req)
            __asm__ volatile ("fence w,w" ::: "memory");
          b->sup_halted = 0u;
          __asm__ volatile ("fence w,w" ::: "memory");
        }
    }
  __asm__ volatile ("fence r,r" ::: "memory");
  if (out_val)
    *out_val = b->rpc_out;
  return b->rpc_ret;
}

/* A new heap region for the current task (rv_rt.c's malloc, its heap
 * full): at least `need` bytes; null if Core 0 has none. */
uint8_t*
rv_heap_grow (uint32_t need, uint32_t* got)
{
  uint32_t      at = 0u;
  const int32_t n  = rv_rpc (RV_RPC_HEAP_GROW, need, 0u, 0u, 0u, &at);
  if (n <= 0 || at == 0u)
    return NULL;
  *got = (uint32_t)n;
  return (uint8_t*)(uintptr_t)at;
}

static void
rv_yield_to_sched (void)
{
  rv_ctx_switch (&g_task_sp[g_cur_slot], g_sched_sp);
}

/* -------------------------------------------------------------------------
 * RV32I + RV32C + RV32A Load/Store/AMO Trap Emulator (0x60000000-0x6FFFFFFF)
 * ------------------------------------------------------------------------- */

void rv_task_finish (uint32_t slot, int32_t rc);

static void
rv_abort_task (uint32_t* regs, uint32_t mcause, uint32_t va, uint32_t insn)
{
  rv_bridge_t* b = RV_BRIDGE;
  b->bad_mcause  = mcause;
  b->bad_mepc    = regs[32];
  b->bad_va      = va;
  b->bad_insn    = insn;
  /* Redirect task return to rv_task_finish(slot, -99) safely! */
  rv_rt_task_drop (g_cur_slot); /* its frame tables (C++ exceptions) */
  g_task_live[g_cur_slot]             = 0u;
  b->tasks[g_cur_slot].exit_code      = -99;
  __asm__ volatile ("fence w,w" ::: "memory");
  b->tasks[g_cur_slot].state          = RV_TASK_DONE;
  /* Switch straight back to supervisor scheduler loop, leaving the trap
   * for good: the trap stack is free again. */
  __asm__ volatile ("csrw mscratch, %0" ::"r"(RV_TRAP_STACK_TOP));
  rv_ctx_switch (&g_task_sp[g_cur_slot], g_sched_sp);
}

/* One access at any alignment (the hart traps on a misaligned one: byte by
 * byte), in the window (Core 0 serves it) or in plain memory. 0: done. */
__attribute__ ((section (".xip_text"), noinline)) static int
rv_mem_op (uint32_t va, uint32_t size, int write, uint32_t* val)
{
  const int win = (va - 0x60000000u) < 0x10000000u;
  if (win && (va & (size - 1u)) == 0u)
    return write ? rv_rpc (RV_RPC_VMEM_WRITE, va, size, *val, 0u, 0)
                 : rv_rpc (RV_RPC_VMEM_READ, va, size, 0u, 0u, val);
  if (!win && !(va >= 0x10000000u && va < 0x12000000u)
      && !(va >= 0x20000000u && va < 0x20082000u))
    return -1;
  if (!win && write && (va & (size - 1u)) == 0u)
    { /* an aligned store (its PSRAM): one, not torn */
      if (size == 4u)
        *(volatile uint32_t*)(uintptr_t)va = *val;
      else if (size == 2u)
        *(volatile uint16_t*)(uintptr_t)va = (uint16_t)*val;
      else
        *(volatile uint8_t*)(uintptr_t)va = (uint8_t)*val;
      return 0;
    }
  uint32_t v = write ? *val : 0u;
  for (uint32_t i = 0u; i < size; ++i)
    {
      uint32_t b = (v >> (8u * i)) & 0xFFu;
      if (win)
        {
          const int rc = write ? rv_rpc (RV_RPC_VMEM_WRITE, va + i, 1u, b, 0u, 0)
                               : rv_rpc (RV_RPC_VMEM_READ, va + i, 1u, 0u, 0u, &b);
          if (rc != 0)
            return rc;
        }
      else if (write)
        ((volatile uint8_t*)(uintptr_t)va)[i] = (uint8_t)b;
      else
        b = ((volatile uint8_t*)(uintptr_t)va)[i];
      if (!write)
        v |= (b & 0xFFu) << (8u * i);
    }
  if (!write)
    *val = v;
  return 0;
}

/* SIO spinlock 31, tlb_smmu's: exclusive access does not work on PSRAM. */
static uint32_t
rv_psram_amo (uint32_t va, uint32_t f5, uint32_t v)
{
  volatile uint32_t* p = (volatile uint32_t*)(uintptr_t)va;
  while (*(volatile uint32_t*)0xD000017Cu == 0u)
    ;
  __asm__ volatile ("fence rw,rw" ::: "memory");
  const uint32_t old = *p;
  *p                 = rv_amo_op (f5, old, v);
  __asm__ volatile ("fence rw,rw" ::: "memory");
  *(volatile uint32_t*)0xD000017Cu = 1u;
  return old;
}

/* User mode (exec -u). PMP entry 6: the flash, read and run (rv_user_init):
 * the app store (its code) and the C++ runtime in rv_sup's flash part,
 * which it runs itself; ahead of it entry 5 refuses rv_sup's own code
 * there (rv_sup.ld); 7: nothing else, ahead of the hardwired 8..10 (ROM,
 * peripherals); 2..4: a small TLB of the pieces of its block, stack,
 * globals block, libraries' window and the regions its heap grew by, loaded
 * at its faults (an entry is a power of two, a block is not); a piece in
 * PSRAM is read only: PSRAM has no exclusive access, so a hardware AMO
 * there never ends (Hazard3 retries its write for ever). Its stores and
 * AMOs fault, and are done here. A call
 * into the supervisor's SRAM faults and runs in M-mode (the gate), back
 * through rv_user_drop (rv_entry.S); the runtime's data in SRAM it may
 * read is read for it (rv_rt_data). */
extern const unix_api_t g_rv_api;
extern void     rv_user_ret (void);
extern void     rv_user_drop (void);
uint32_t        g_ura[RV_MAX_TASKS]; /* where a gated call returns to */
static uint32_t g_upmp;              /* the next of entries 2..4 */

__attribute__ ((section (".xip_text"), noinline)) static void
rv_user_init (void)
{
  extern const char __rv_xsup[], __rv_xsup_end[]; /* rv_sup.ld */
  const uint32_t    own = ((uint32_t)(uintptr_t)__rv_xsup >> 2) | ((uint32_t)(__rv_xsup_end - __rv_xsup) / 8u - 1u);
  __asm__ volatile ("csrw pmpaddr5, %0\n\tcsrw pmpaddr6, %1\n\tcsrw pmpaddr7, %2\n\tcsrs pmpcfg1, %3"
                    ::"r"(own), "r"(0x041FFFFFu), "r"(0x1FFFFFFFu), "r"(0x181D1800u));
}

/* A fault of a task in user mode at va (a fetch: its pc): 1 if handled, 2
 * if va is the C++ runtime's data, which it may read, 3 if a write to its
 * own PSRAM (done for it). */
__attribute__ ((section (".xip_text"), noinline)) static int
rv_user_trap (uint32_t* regs, uint32_t va)
{
  uint32_t m;
  __asm__ volatile ("csrr %0, mstatus" : "=r"(m));
  if (m & (3u << 11))
    return 0; /* taken in M-mode */
  if (regs[33] == 1u)
    {
      const uint32_t* api = (const uint32_t*)&g_rv_api;
      unsigned        i   = 0u;
      while (i < sizeof (g_rv_api) / 4u && api[i] != va)
        i++;
      if (i == sizeof (g_rv_api) / 4u && rv_rt_gate (va))
        i = 0u; /* a function of the export table: the same */
      if (i < sizeof (g_rv_api) / 4u || va == (uint32_t)(uintptr_t)rv_user_ret)
        {
          __asm__ volatile ("csrs mstatus, %0" ::"r"(3u << 11)); /* mret to M-mode */
          if (i < sizeof (g_rv_api) / 4u)
            {
              g_ura[g_cur_slot] = regs[1];
              regs[1]           = (uint32_t)(uintptr_t)rv_user_drop;
            }
          else /* its return from app_entry: its atexit functions and destructors in M-mode */
            {
              regs[11] = regs[10];
              regs[10] = g_cur_slot;
              regs[32] = (uint32_t)(uintptr_t)rv_task_exit;
            }
          return 1;
        }
    }
  if (regs[33] == 5u && rv_rt_data (va))
    return 2;
  const rv_task_slot_t* t = &RV_BRIDGE->tasks[g_cur_slot];
  if (va - ((t->stack_lo + 63u) & ~63u) < 64u)
    return 0; /* its guard */
  uint32_t lo = 0u, hi = 0u;
  for (unsigned r = 0u; r < 8u && hi == 0u; r += 2u)
    if (va - (t->user[r] << 2) < (t->user[r + 1u] << 2) - (t->user[r] << 2))
      lo = t->user[r] << 2, hi = t->user[r + 1u] << 2;
  if (hi != 0u || rv_rt_rgn (va, &lo, &hi))
    {
      uint32_t len = 32u;
      while (len < 0x10000000u && (va & ~(2u * len - 1u)) >= lo && (va & ~(2u * len - 1u)) + 2u * len <= hi)
        len *= 2u;
      const uint32_t a = ((va & ~(len - 1u)) >> 2) | ((len >> 3) - 1u);
      uint32_t       p2, p3, p4;
      __asm__ volatile ("csrr %0, pmpaddr2\n\tcsrr %1, pmpaddr3\n\tcsrr %2, pmpaddr4" : "=r"(p2), "=r"(p3), "=r"(p4));
      const int ps = va - 0x11000000u < 0x01000000u;
      if (a == (p2 | 3u) || a == (p3 | 3u) || a == (p4 | 3u)) /* its 2 LSBs read 0 */
        return ps && regs[33] == 7u ? 3 : 0; /* loaded: a write to its PSRAM, or not the PMP */
      const uint32_t c = ps ? 0x1Cu : 0x1Fu; /* NAPOT; R (W, X): Hazard3's order (RP2350-E6) */
      if (g_upmp == 0u)
        __asm__ volatile ("csrc pmpcfg0, %0\n\tcsrw pmpaddr2, %1\n\tcsrs pmpcfg0, %2" ::"r"(0xFFu << 16), "r"(a), "r"(c << 16));
      else if (g_upmp == 1u)
        __asm__ volatile ("csrc pmpcfg0, %0\n\tcsrw pmpaddr3, %1\n\tcsrs pmpcfg0, %2" ::"r"(0xFFu << 24), "r"(a), "r"(c << 24));
      else
        __asm__ volatile ("csrc pmpcfg1, %0\n\tcsrw pmpaddr4, %1\n\tcsrs pmpcfg1, %2" ::"r"(0xFFu), "r"(a), "r"(c));
      g_upmp = (g_upmp + 1u) % 3u;
      return 1;
    }
  return 0;
}

void
rv_trap_handler (uint32_t* regs)
{
  const uint32_t mepc = regs[32], mcause = regs[33];

  if (mcause == 0x80000003u)
    {
      /* Software interrupt, from Core 0: end the running task if it must
       * (stop_req 2, kill -9) and is in its own code, not in here. */
      *(volatile uint32_t*)RV_SIO_SOFTIRQ = RV_SOFTIRQ_CORE1_CLR;
      if (RV_BRIDGE->tasks[g_cur_slot].stop_req == 2u && g_task_live[g_cur_slot]
          && mepc - APP_STORE_BASE < APP_STORE_MB * 0x100000u)
        {
          regs[32] = (uint32_t)(uintptr_t)rv_task_finish;
          regs[10] = g_cur_slot;
          regs[11] = (uint32_t)-9;
          regs[1]  = 0u;
          __asm__ volatile ("csrs mstatus, %0" ::"r"(3u << 11)); /* in M-mode (user mode) */
        }
      return;
    }
  if (mcause == 1u && RV_BRIDGE->tasks[g_cur_slot].user[1] && rv_user_trap (regs, mepc))
    return;

  /* Loads, stores and atomics: access faults (5, 7: the window, atomics on
   * PSRAM) and misaligned ones (4, 6). */
  rv_mem_insn_t d;
  if (mcause < 4u || mcause > 7u || !rv_decode_mem (mepc, regs, regs[2], &d))
    {
      rv_abort_task (regs, mcause, 0u, 0u);
      return;
    }

  const int win = (d.va - 0x60000000u) < 0x10000000u;
  int       urt = 0, own = 0; /* user mode: a load of the C++ runtime's data, a write to its PSRAM */
  const int user = RV_BRIDGE->tasks[g_cur_slot].user[1] != 0u;
  if (!win && (mcause & 1u) && user)
    {
      urt = rv_user_trap (regs, d.va);
      if (urt == 1)
        return; /* a piece of its own memory */
      own = urt == 3;
      urt = urt == 2 && d.op == RV_OP_LOAD;
    }
  uint32_t  v   = regs[d.rs2];
  int       rc  = -1;
  switch (d.op)
    {
    case RV_OP_LOAD:
    case RV_OP_STORE:
      if (win || urt || (own && d.op == RV_OP_STORE) || (d.va & (d.size - 1u)) != 0u) /* else a real bus fault */
        rc = rv_mem_op (d.va, d.size, d.op == RV_OP_STORE, &v);
      v = rv_load_ext (&d, v);
      break;
    case RV_OP_LR:
      if (win)
        rc = rv_rpc (RV_RPC_VMEM_READ, d.va, 4u, 0u, 0u, &v);
      break;
    case RV_OP_SC:
      if (win)
        {
          v  = rv_rpc (RV_RPC_VMEM_WRITE, d.va, 4u, v, 0u, 0) != 0;
          rc = 0;
        }
      break;
    default:
      if (win)
        rc = rv_rpc (RV_RPC_VMEM_AMO, d.va, d.f5, v, 0u, &v);
      else if (d.va - 0x11000000u < 0x01000000u && (d.va & 3u) == 0u && (own || !user))
        {
          v  = rv_psram_amo (d.va, d.f5, v);
          rc = 0;
        }
      break;
    }
  if (rc != 0)
    {
      rv_abort_task (regs, mcause, d.va, d.insn);
      return;
    }
  if (d.op != RV_OP_STORE && d.rd != 0u)
    regs[d.rd] = v;
  RV_BRIDGE->fault_count++;
  regs[32] = mepc + d.len;
}

/* -------------------------------------------------------------------------
 * Native RISC-V unix_api_t Syscall Table (forwards to Core 0 ARM proxy!)
 * ------------------------------------------------------------------------- */

static void rv_sys_sleep_ms (uint32_t ms);
static int  rv_sys_should_stop (void);

/* In flash, with the C++ runtime: only task code runs it. */
#define XIP __attribute__ ((section (".xip_text"), noinline))

/* Files and pipes: the other core never waits, this task does. */
XIP static int32_t
rv_sys_call (uint32_t op, uint32_t a, uint32_t b, uint32_t c)
{
  uint32_t done = 0u; /* a write: the bytes that are out */
  for (;;)
    {
      int32_t r = rv_rpc (RV_RPC_CALL, op, a, b, c, 0);
      if (r == -U_EAGAIN)
        {
          r = -U_EINTR;
          if (!rv_sys_should_stop ())
            {
              rv_sys_sleep_ms (2u);
              continue;
            }
        }
      else if (op == U_CALL_WRITE && r > 0)
        {
          done += (uint32_t)r;
          b += (uint32_t)r;
          c -= (uint32_t)r;
          if (c != 0u)
            continue;
        }
      return done ? (int32_t)done : r;
    }
}

/* A task in user mode passed p (len 0: a string): may it use it itself?
 * Its regions (user pairs, the regions its heap grew by), the flash to read.
 * Not: it ends with -99, as for an access of its own. */
XIP static int
rv_str_end (const char* c, uint32_t hi)
{
  while ((uint32_t)(uintptr_t)c < hi && *c)
    c++;
  return (uint32_t)(uintptr_t)c < hi;
}

XIP static void
rv_user_ptr (const void* p, uint32_t len, int write)
{
  const uint32_t* u  = RV_BRIDGE->tasks[g_cur_slot].user;
  const uint32_t  va = (uint32_t)(uintptr_t)p;
  uint32_t        lo = 0u, hi = !write && va - 0x10000000u < 0x01000000u ? 0x11000000u : 0u;
  if (u[1] == 0u)
    return;
  for (unsigned r = 0u; r < 8u && hi == 0u; r += 2u)
    if (va - (u[r] << 2) < (u[r + 1u] << 2) - (u[r] << 2))
      hi = u[r + 1u] << 2;
  if ((hi != 0u || rv_rt_rgn (va, &lo, &hi))
      && (len ? va + len - 1u >= va && va + len - 1u < hi : rv_str_end (p, hi)))
    return;
  RV_BRIDGE->bad_mcause = write ? 7u : 5u;
  RV_BRIDGE->bad_mepc   = g_ura[g_cur_slot];
  RV_BRIDGE->bad_va     = va;
  rv_task_finish (g_cur_slot, -99);
}

XIP static void
rv_sys_puts (const char* s)
{
  if (s)
    {
      rv_user_ptr (s, 0u, 0);
      (void)rv_sys_call (U_CALL_WRITE, 1u, (uint32_t)(uintptr_t)s, strlen (s));
    }
}

XIP static void
rv_sys_put_hex (const char* p, uint32_t v)
{
  (void)rv_sys_call (GUEST_CALL_PUT_HEX, (uint32_t)(uintptr_t)p, v, 0u);
}

XIP static void
rv_sys_put_dec (const char* p, uint32_t v)
{
  (void)rv_sys_call (GUEST_CALL_PUT_DEC, (uint32_t)(uintptr_t)p, v, 0u);
}

static void*
rv_sys_mmap (void* addr, size_t len, uint32_t prot, uint32_t flags)
{
  uint32_t out = 0u;
  (void)rv_rpc (RV_RPC_MMAP, (uint32_t)(uintptr_t)addr, (uint32_t)len, prot,
                flags, &out);
  return (void*)(uintptr_t)out;
}

static int
rv_sys_munmap (void* addr, size_t len)
{
  return (int)rv_rpc (RV_RPC_MUNMAP, (uint32_t)(uintptr_t)addr, (uint32_t)len,
                      0u, 0u, 0);
}

static int
rv_sys_mprotect (void* addr, size_t len, uint32_t prot)
{
  return (int)rv_rpc (RV_RPC_MPROTECT, (uint32_t)(uintptr_t)addr,
                      (uint32_t)len, prot, 0u, 0);
}

static void*
rv_sys_vmalloc (size_t bytes)
{
  uint32_t out = 0u;
  (void)rv_rpc (RV_RPC_VMALLOC, (uint32_t)bytes, 0u, 0u, 0u, &out);
  return (void*)(uintptr_t)out;
}

static void
rv_sys_vfree (void* ptr)
{
  (void)rv_rpc (RV_RPC_VFREE, (uint32_t)(uintptr_t)ptr, 0u, 0u, 0u, 0);
}

static uint32_t
rv_sys_getpid (void)
{
  uint32_t out = 0u;
  (void)rv_rpc (RV_RPC_GETPID, 0u, 0u, 0u, 0u, &out);
  return out;
}

static uint32_t
rv_sys_getcpu (void)
{
  return 1u; /* Hazard3 RISC-V runs on Core 1! */
}

static uint32_t
rv_sys_getasid (void)
{
  uint32_t out = 0u;
  (void)rv_rpc (RV_RPC_GETASID, 0u, 0u, 0u, 0u, &out);
  return out;
}

static uint32_t
rv_sys_cycles (void)
{
  uint32_t c;
  __asm__ volatile ("csrr %0, mcycle" : "=r"(c));
  return c;
}

static int
rv_sys_write_file (const char* name, const void* data, uint32_t len)
{
  return (int)rv_rpc (RV_RPC_WRITE_FILE, (uint32_t)(uintptr_t)name,
                      (uint32_t)(uintptr_t)data, len, 0u, 0);
}

static int
rv_sys_read_file (const char* name, void* dst, uint32_t max_len,
                  uint32_t* out_len)
{
  uint32_t got = 0u;
  int      r   = (int)rv_rpc (RV_RPC_READ_FILE, (uint32_t)(uintptr_t)name,
                              (uint32_t)(uintptr_t)dst, max_len, 0u, &got);
  if (out_len)
    {
      rv_user_ptr (out_len, 4u, 1);
      *out_len = got;
    }
  return r;
}

static void
rv_sys_yield (void)
{
  rv_yield_to_sched ();
}

static int
rv_sys_thread_create (upic_thread_fn fn, uint32_t arg)
{
  (void)fn;
  (void)arg;
  return -1; /* single-core RV32 tasks use cooperative multi-process slots */
}

static int
rv_sys_thread_join (int tid)
{
  (void)tid;
  return -1;
}

static void
rv_sys_sleep_ms (uint32_t ms)
{
  g_task_wake_us[g_cur_slot]  = timer_us () + ms * 1000u;
  g_task_sleeping[g_cur_slot] = 1u;
  rv_yield_to_sched ();
}

static int
rv_sys_should_stop (void)
{
  return RV_BRIDGE->tasks[g_cur_slot].stop_req ? 1 : 0;
}

XIP static void*
rv_sys_shm_open (const char* name, size_t bytes, uint32_t flags)
{
  uint32_t out = 0u;
  (void)rv_rpc (RV_RPC_SHM_OPEN, (uint32_t)(uintptr_t)name, (uint32_t)bytes,
                flags, 0u, &out);
  return (void*)(uintptr_t)out;
}

XIP static int
rv_sys_shm_close (const char* name)
{
  return (int)rv_rpc (RV_RPC_SHM_CLOSE, (uint32_t)(uintptr_t)name, 0u, 0u, 0u,
                      0);
}

static int
rv_sys_shm_unlink (const char* name)
{
  return (int)rv_rpc (RV_RPC_SHM_UNLINK, (uint32_t)(uintptr_t)name, 0u, 0u, 0u,
                      0);
}

static int
rv_sys_getc_nonblock (void)
{
  int c = (int)rv_rpc (RV_RPC_GETC_NONBLOCK, 0u, 0u, 0u, 0u, 0);
  return c >= 0 ? c : -1;
}

static int
rv_sys_getc (void)
{
  while (!RV_BRIDGE->tasks[g_cur_slot].stop_req)
    {
      int c = (int)rv_rpc (RV_RPC_GETC_NONBLOCK, 0u, 0u, 0u, 0u, 0);
      if (c >= 0)
        return c;
      if (c == -2) /* the end of the file or pipe it reads */
        break;
      rv_sys_sleep_ms (5u);
    }
  return -1;
}

static uint32_t
rv_sys_atomic_add (volatile uint32_t* addr, uint32_t delta)
{
  uint32_t va = (uint32_t)(uintptr_t)addr;
  if ((va - 0x60000000u) < 0x10000000u)
    {
      uint32_t old_v = 0u;
      (void)rv_rpc (RV_RPC_VMEM_AMO, va, 0x00u, delta, 0u, &old_v);
      return old_v;
    }
  rv_user_ptr ((const void*)addr, 4u, 1);
  if (va - 0x20000000u >= 0x82000u) /* not in SRAM: no exclusive access */
    return rv_psram_amo (va, 0x00u, delta);
  return __atomic_fetch_add (addr, delta, __ATOMIC_SEQ_CST);
}

static int
rv_sys_vread (const void* va, void* dst, uint32_t len)
{
  return (int)rv_rpc (RV_RPC_VREAD, (uint32_t)(uintptr_t)va,
                      (uint32_t)(uintptr_t)dst, len, 0u, 0);
}

static int
rv_sys_vwrite (void* va, const void* src, uint32_t len)
{
  return (int)rv_rpc (RV_RPC_VWRITE, (uint32_t)(uintptr_t)va,
                      (uint32_t)(uintptr_t)src, len, 0u, 0);
}

static const void*
rv_sys_flash_map (const char* name, uint32_t* size)
{
  uint32_t out = 0u;
  int32_t  sz  = rv_rpc (RV_RPC_FLASH_MAP, (uint32_t)(uintptr_t)name,
                              0u, 0u, 0u, &out);
  if (sz < 0)
    return 0;
  if (size)
    {
      rv_user_ptr (size, 4u, 1);
      *size = (uint32_t)sz;
    }
  return (const void*)(uintptr_t)out;
}

static void*
rv_sys_flash_mmap_w (const char* name, uint32_t* size, uint32_t rw)
{
  uint32_t out = 0u;
  int32_t  sz  = rv_rpc (RV_RPC_FLASH_MMAP, (uint32_t)(uintptr_t)name,
                              rw, 0u, 0u, &out);
  if (sz < 0)
    return 0;
  if (size)
    {
      rv_user_ptr (size, 4u, 1);
      *size = (uint32_t)sz;
    }
  return (void*)(uintptr_t)out;
}

static void*
rv_sys_flash_mmap (const char* name, uint32_t* size)
{
  return rv_sys_flash_mmap_w (name, size, 0u);
}

static void*
rv_sys_flash_mmap_rw (const char* name, uint32_t* size)
{
  return rv_sys_flash_mmap_w (name, size, 1u);
}

const unix_api_t g_rv_api = {
  rv_sys_puts,          rv_sys_put_hex,       rv_sys_put_dec,
  rv_sys_mmap,          rv_sys_munmap,        rv_sys_mprotect,
  rv_sys_vmalloc,       rv_sys_vfree,         rv_sys_getpid,
  rv_sys_getcpu,        rv_sys_getasid,       rv_sys_cycles,
  rv_sys_write_file,    rv_sys_read_file,     rv_sys_yield,
  rv_sys_thread_create, rv_sys_thread_join,   rv_sys_sleep_ms,
  rv_sys_should_stop,   rv_sys_shm_open,      rv_sys_shm_close,
  rv_sys_shm_unlink,    rv_sys_getc,          rv_sys_getc_nonblock,
  rv_sys_atomic_add,    rv_sys_vread,         rv_sys_vwrite,
  rv_sys_flash_map,     rv_sys_flash_mmap,    rv_sys_flash_mmap_rw,
  rv_sys_call
};

static void
rv_task_end (uint32_t slot, int32_t rc)
{
  rv_rt_task_drop (slot); /* the frame tables its destructors did not drop */
  g_task_live[slot]             = 0u;
  g_task_sleeping[slot]         = 0u;
  RV_BRIDGE->tasks[slot].exit_code = rc;
  __asm__ volatile ("fence w,w" ::: "memory");
  RV_BRIDGE->tasks[slot].state  = RV_TASK_DONE;
}

/* Called from rv_task_trampoline when a RISC-V PIC app returns! */
void
rv_task_finish (uint32_t slot, int32_t rc)
{
  rv_task_end (slot, rc);
  rv_ctx_switch (&g_task_sp[slot], g_sched_sp);
}

static void
rv_prepare_task (uint32_t slot)
{
  rv_task_slot_t* t   = &RV_BRIDGE->tasks[slot];
  uint32_t*       sp  = (uint32_t*)(uintptr_t)(t->stack_top & ~15u);
  sp                 -= 14u; /* 56 bytes matching rv_ctx_switch frame */
  for (unsigned i = 0u; i < 14u; ++i)
    sp[i] = 0u;
  sp[0] = (uint32_t)(uintptr_t)rv_task_trampoline;    /* ra */
  sp[4] = slot;                                       /* s3 = slot */

  g_task_sp[slot]       = sp;
  g_task_sleeping[slot] = 0u;
  g_task_live[slot]     = 1u;
  t->state              = RV_TASK_RUNNING;
  __asm__ volatile ("fence.i" ::: "memory");
  t->cmd                = 0u;
}

void
rv_sup_main (void)
{
  rv_bridge_t* b = RV_BRIDGE;
  rv_rt_init (); /* its own frame tables and constructors */
  __asm__ volatile ("csrw mcountinhibit, zero"); /* mcycle counts (sys_cycles) */
  for (unsigned i = 0u; i < RV_MAX_TASKS; ++i)
    {
      g_task_live[i]     = 0u;
      g_task_sleeping[i] = 0u;
    }

  __asm__ volatile ("fence w,w" ::: "memory");
  b->sup_alive = RV_SUP_ALIVE_MAGIC;

  __asm__ volatile ("csrw mie, %0" ::"r"(8u)); /* MSIE: rv_trap_handler */
  rv_user_init ();

  uint32_t rr = 0u;
  for (;;)
    {
      /* Again at each turn: an aborted task leaves its trap without mret. */
      __asm__ volatile ("csrsi mstatus, 8");
      if (b->sup_halt_req)
        {
          /* Parked for a flash write on Core 0 (XIP is off): stay in this
           * SRAM loop until Core 0 clears sup_halt_req, then resume the
           * scheduler. core1_leave_guest() leaves it set and resets us. */
          __asm__ volatile ("fence w,w" ::: "memory");
          b->sup_halted = 1u;
          /* Busy-wait: a temporary park must notice the release. WFI
           * would sleep forever here (interrupts are off on this core). */
          while (b->sup_halt_req)
            __asm__ volatile ("fence w,w" ::: "memory");
          b->sup_halted = 0u;
          __asm__ volatile ("fence w,w" ::: "memory");
        }

      /* Check for newly launched RISC-V apps from Core 0. */
      for (unsigned i = 0u; i < RV_MAX_TASKS; ++i)
        if (b->tasks[i].cmd == 1u && !g_task_live[i])
          rv_prepare_task (i);

      /* Pick next runnable RISC-V task in round-robin order. */
      uint32_t now = timer_us ();
      uint32_t ran = 0u;
      for (unsigned step = 0u; step < RV_MAX_TASKS; ++step)
        {
          uint32_t idx = (rr + step) % RV_MAX_TASKS;
          if (!g_task_live[idx])
            continue;
          /* kill -9: a task that is switched out is at a safe point, so it
           * just does not run again. The interrupt alone will not do: it must
           * find the task in its own code, where one that sleeps hardly is. */
          if (b->tasks[idx].stop_req == 2u)
            {
              rv_task_end (idx, -9);
              continue;
            }
          if (g_task_sleeping[idx])
            {
              /* Wake early if stop_req was set (instant kill!) or timer elapsed. */
              if (b->tasks[idx].stop_req
                  || (int32_t)(now - g_task_wake_us[idx]) >= 0)
                g_task_sleeping[idx] = 0u;
              else
                continue;
            }
          g_cur_slot = idx;
          rr         = (idx + 1u) % RV_MAX_TASKS;
          /* Its stack check: PMP entry 1 refuses the 64 bytes at the bottom
           * of its stack (an overflow faults there at once, rv_abort_task). */
          const uint32_t g = (b->tasks[idx].stack_lo + 63u) & ~63u;
          __asm__ volatile ("csrw pmpaddr1, %0\n\tcsrs pmpcfg0, %1" ::"r"((g >> 2) | 7u), "r"(0x18u << 8));
          rv_ctx_switch (&g_sched_sp, g_task_sp[idx]);
          /* Off: its guard, and the pieces its user mode loaded. */
          __asm__ volatile ("csrc pmpcfg0, %0\n\tcsrc pmpcfg1, %1\n\tcsrw pmpaddr2, zero\n\tcsrw pmpaddr3, zero\n\tcsrw pmpaddr4, zero"
                            ::"r"(0xFFFFFF00u), "r"(0xFFu));
          ran = 1u;
          break;
        }
      (void)ran;
    }
}
