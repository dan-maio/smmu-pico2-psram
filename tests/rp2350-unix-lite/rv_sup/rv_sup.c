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

#include <stdint.h>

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
void rv_rt_task_drop (uint32_t slot);

/* Synchronous RPC call from Core 1 (Hazard3) to Core 0 (ARM proxy thread). */
static int32_t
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
       * itself needs that write (overlay_load, flash put), this task is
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

static inline int32_t
sext (uint32_t v, unsigned bits)
{
  uint32_t m = 1u << (bits - 1u);
  return (int32_t)((v ^ m) - m);
}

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
  /* Switch straight back to supervisor scheduler loop! */
  rv_ctx_switch (&g_task_sp[g_cur_slot], g_sched_sp);
}

void
rv_trap_handler (uint32_t* regs)
{
  uint32_t mepc   = regs[32];
  uint32_t mcause = regs[33];

  /* Code-VMEM page fault: a guest PSRAM code page was left as trap stubs
   * (0x0000/0x0001 illegal instruction) by the paged loader. Ask Core 0 to
   * page it in; if loaded, return to the same PC and retry the instruction. */
  if (mcause == 2u || mcause == 3u)
    {
      if (rv_rpc (RV_RPC_CODE_FAULT, mepc, 0u, 0u, 0u, NULL) == 1)
        return;
      rv_abort_task (regs, mcause, 0u, 0u);
      return;
    }

  /* Only emulate synchronous Load Access Fault (5) and Store/AMO Fault (7). */
  if (mcause != 5u && mcause != 7u)
    {
      rv_abort_task (regs, mcause, 0u, 0u);
      return;
    }

  uint16_t h0 = *(const uint16_t*)(uintptr_t)mepc;
  uint32_t va = 0u;

  if ((h0 & 3u) != 3u)
    {
      /* 16-bit compressed RV32C load/store instruction. */
      uint32_t q  = h0 & 3u;
      uint32_t op = (h0 >> 13) & 7u;
      if (q == 0u && (op == 2u || op == 6u))
        {
          /* C.LW (op=2) / C.SW (op=6): uimm[5:3]=12:10, [2]=6, [6]=5 */
          uint32_t rs1 = 8u + ((h0 >> 7) & 7u);
          uint32_t rd2 = 8u + ((h0 >> 2) & 7u);
          uint32_t imm = (((h0 >> 6) & 1u) << 2) | (((h0 >> 10) & 7u) << 3)
                         | (((h0 >> 5) & 1u) << 6);
          va = regs[rs1] + imm;
          if ((va - 0x60000000u) >= 0x10000000u)
            {
              rv_abort_task (regs, mcause, va, h0);
              return;
            }
          if (op == 2u)
            {
              uint32_t val = 0u;
              if (rv_rpc (RV_RPC_VMEM_READ, va, 4u, 0u, 0u, &val) != 0)
                {
                  rv_abort_task (regs, mcause, va, h0);
                  return;
                }
              regs[rd2] = val;
            }
          else
            {
              if (rv_rpc (RV_RPC_VMEM_WRITE, va, 4u, regs[rd2], 0u, 0) != 0)
                {
                  rv_abort_task (regs, mcause, va, h0);
                  return;
                }
            }
          RV_BRIDGE->fault_count++;
          regs[32] = mepc + 2u;
          return;
        }
      if (q == 2u && op == 2u)
        {
          /* C.LWSP: uimm[5]=12, [4:2]=6:4, [7:6]=3:2 */
          uint32_t rd  = (h0 >> 7) & 31u;
          uint32_t imm = (((h0 >> 4) & 7u) << 2) | (((h0 >> 12) & 1u) << 5)
                         | (((h0 >> 2) & 3u) << 6);
          va = regs[2] + imm;
          if ((va - 0x60000000u) >= 0x10000000u)
            {
              rv_abort_task (regs, mcause, va, h0);
              return;
            }
          uint32_t val = 0u;
          if (rv_rpc (RV_RPC_VMEM_READ, va, 4u, 0u, 0u, &val) != 0)
            {
              rv_abort_task (regs, mcause, va, h0);
              return;
            }
          if (rd != 0u)
            regs[rd] = val;
          RV_BRIDGE->fault_count++;
          regs[32] = mepc + 2u;
          return;
        }
      if (q == 2u && op == 6u)
        {
          /* C.SWSP: uimm[5:2]=12:9, [7:6]=8:7 */
          uint32_t rs2 = (h0 >> 2) & 31u;
          uint32_t imm = (((h0 >> 9) & 15u) << 2) | (((h0 >> 7) & 3u) << 6);
          va           = regs[2] + imm;
          if ((va - 0x60000000u) >= 0x10000000u)
            {
              rv_abort_task (regs, mcause, va, h0);
              return;
            }
          if (rv_rpc (RV_RPC_VMEM_WRITE, va, 4u, regs[rs2], 0u, 0) != 0)
            {
              rv_abort_task (regs, mcause, va, h0);
              return;
            }
          RV_BRIDGE->fault_count++;
          regs[32] = mepc + 2u;
          return;
        }
      rv_abort_task (regs, mcause, 0u, h0);
      return;
    }

  /* 32-bit RV32I / RV32A instruction. */
  uint16_t h1   = *(const uint16_t*)(uintptr_t)(mepc + 2u);
  uint32_t insn = (uint32_t)h0 | ((uint32_t)h1 << 16);
  uint32_t opc  = insn & 0x7Fu;
  uint32_t rd   = (insn >> 7) & 31u;
  uint32_t f3   = (insn >> 12) & 7u;
  uint32_t rs1  = (insn >> 15) & 31u;
  uint32_t rs2  = (insn >> 20) & 31u;

  if (opc == 0x03u) /* LOAD: LB, LH, LW, LBU, LHU */
    {
      int32_t  imm  = sext (insn >> 20, 12u);
      uint32_t size = (f3 == 0u || f3 == 4u) ? 1u : ((f3 == 1u || f3 == 5u) ? 2u : 4u);
      va            = regs[rs1] + (uint32_t)imm;
      if ((va - 0x60000000u) >= 0x10000000u)
        {
          rv_abort_task (regs, mcause, va, insn);
          return;
        }
      uint32_t val = 0u;
      if (rv_rpc (RV_RPC_VMEM_READ, va, size, 0u, 0u, &val) != 0)
        {
          rv_abort_task (regs, mcause, va, insn);
          return;
        }
      if (f3 == 0u)
        val = (uint32_t)sext (val & 0xFFu, 8u);
      else if (f3 == 1u)
        val = (uint32_t)sext (val & 0xFFFFu, 16u);
      if (rd != 0u)
        regs[rd] = val;
      RV_BRIDGE->fault_count++;
      regs[32] = mepc + 4u;
      return;
    }

  if (opc == 0x23u) /* STORE: SB, SH, SW */
    {
      uint32_t simm = ((insn >> 7) & 0x1Fu) | (((insn >> 25) & 0x7Fu) << 5);
      int32_t  imm  = sext (simm, 12u);
      uint32_t size = (f3 == 0u) ? 1u : ((f3 == 1u) ? 2u : 4u);
      va            = regs[rs1] + (uint32_t)imm;
      if ((va - 0x60000000u) >= 0x10000000u)
        {
          rv_abort_task (regs, mcause, va, insn);
          return;
        }
      if (rv_rpc (RV_RPC_VMEM_WRITE, va, size, regs[rs2], 0u, 0) != 0)
        {
          rv_abort_task (regs, mcause, va, insn);
          return;
        }
      RV_BRIDGE->fault_count++;
      regs[32] = mepc + 4u;
      return;
    }

  if (opc == 0x2Fu && f3 == 2u) /* RV32A: LR.W, SC.W, AMO*.W */
    {
      uint32_t f5 = (insn >> 27) & 0x1Fu;
      va          = regs[rs1];
      if ((va - 0x60000000u) >= 0x10000000u)
        {
          rv_abort_task (regs, mcause, va, insn);
          return;
        }
      if (f5 == 0x02u) /* LR.W */
        {
          uint32_t val = 0u;
          if (rv_rpc (RV_RPC_VMEM_READ, va, 4u, 0u, 0u, &val) != 0)
            {
              rv_abort_task (regs, mcause, va, insn);
              return;
            }
          if (rd != 0u)
            regs[rd] = val;
        }
      else if (f5 == 0x03u) /* SC.W */
        {
          int32_t rc = rv_rpc (RV_RPC_VMEM_WRITE, va, 4u, regs[rs2], 0u, 0);
          if (rd != 0u)
            regs[rd] = (rc == 0) ? 0u : 1u;
        }
      else /* AMOADD / AMOSWAP / AMOXOR / AMOAND / AMOOR / AMOMIN / AMOMAX */
        {
          uint32_t old_v = 0u;
          if (rv_rpc (RV_RPC_VMEM_AMO, va, f5, regs[rs2], 0u, &old_v) != 0)
            {
              rv_abort_task (regs, mcause, va, insn);
              return;
            }
          if (rd != 0u)
            regs[rd] = old_v;
        }
      RV_BRIDGE->fault_count++;
      regs[32] = mepc + 4u;
      return;
    }

  rv_abort_task (regs, mcause, va, insn);
}

/* -------------------------------------------------------------------------
 * Native RISC-V unix_api_t Syscall Table (forwards to Core 0 ARM proxy!)
 * ------------------------------------------------------------------------- */

static void
rv_sys_puts (const char* s)
{
  (void)rv_rpc (RV_RPC_PUTS, (uint32_t)(uintptr_t)s, 0u, 0u, 0u, 0);
}

static void
rv_sys_put_hex (const char* p, uint32_t v)
{
  (void)rv_rpc (RV_RPC_PUT_HEX, (uint32_t)(uintptr_t)p, v, 0u, 0u, 0);
}

static void
rv_sys_put_dec (const char* p, uint32_t v)
{
  (void)rv_rpc (RV_RPC_PUT_DEC, (uint32_t)(uintptr_t)p, v, 0u, 0u, 0);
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
    *out_len = got;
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

static void*
rv_sys_shm_open (const char* name, size_t bytes, uint32_t flags)
{
  uint32_t out = 0u;
  (void)rv_rpc (RV_RPC_SHM_OPEN, (uint32_t)(uintptr_t)name, (uint32_t)bytes,
                flags, 0u, &out);
  return (void*)(uintptr_t)out;
}

static int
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
  return (int)rv_rpc (RV_RPC_GETC_NONBLOCK, 0u, 0u, 0u, 0u, 0);
}

static int
rv_sys_getc (void)
{
  while (!RV_BRIDGE->tasks[g_cur_slot].stop_req)
    {
      int c = rv_sys_getc_nonblock ();
      if (c >= 0)
        return c;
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
    *size = (uint32_t)sz;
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
    *size = (uint32_t)sz;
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

static void*
rv_sys_overlay_load (const char* name)
{
  uint32_t out = 0u;
  if (name == 0 || rv_rpc (RV_RPC_OVERLAY_LOAD, (uint32_t)(uintptr_t)name,
                           0u, 0u, 0u, &out)
                       != 0)
    return 0;
  return (void*)(uintptr_t)out;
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
  rv_sys_overlay_load
};

/* Called from rv_task_trampoline when a RISC-V PIC app returns! */
void
rv_task_finish (uint32_t slot, int32_t rc)
{
  rv_rt_task_drop (slot); /* the frame tables its destructors did not drop */
  g_task_live[slot]             = 0u;
  g_task_sleeping[slot]         = 0u;
  RV_BRIDGE->tasks[slot].exit_code = rc;
  __asm__ volatile ("fence w,w" ::: "memory");
  RV_BRIDGE->tasks[slot].state  = RV_TASK_DONE;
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
  for (unsigned i = 0u; i < RV_MAX_TASKS; ++i)
    {
      g_task_live[i]     = 0u;
      g_task_sleeping[i] = 0u;
    }

  __asm__ volatile ("fence w,w" ::: "memory");
  b->sup_alive = RV_SUP_ALIVE_MAGIC;

  uint32_t rr = 0u;
  for (;;)
    {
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
          rv_ctx_switch (&g_sched_sp, g_task_sp[idx]);
          ran = 1u;
          break;
        }
      (void)ran;
    }
}
