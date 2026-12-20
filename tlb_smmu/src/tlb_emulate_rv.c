/*
 * tlb_emulate_rv.c - Hazard3 RV32I + RV32C + RV32A instruction emulator with
 *                    inline 32-entry 2-way ASID Software TLB fast path.
 *
 * Hooks directly into micro-os-plus-iii-riscv's weak riscv_trap_exception_hook()
 * (src/trap.cpp), requiring ZERO modifications to the RISC-V µOS++ kernel!
 *
 * Note on ctx_t (micro-os-plus-iii-riscv/include/port_ctx.hpp):
 *   - frame[0]        = mepc (x0 is hardwired 0)
 *   - frame[1..31]    = x1..x31 EXCEPT x2 (sp) is implicit:
 *                       sp = (uint32_t)(uintptr_t)frame + 144u (PORT_CTX_SIZE)
 *   - Hazard3 hardwires mtval = 0 on RP2350, so VA is always decoded from mepc!
 */

#include "tlb_internal.h"

#include <string.h>

/* Matches ctx_t in micro-os-plus-iii-riscv/include/port_ctx.hpp on RV32 (no FPU). */
#define RV_CTX_SIZE_BYTES 144u

static inline int32_t
sext32 (uint32_t v, unsigned bits)
{
  uint32_t m = 1u << (bits - 1u);
  return (int32_t)((v ^ m) - m);
}

static inline uint32_t
rv_get_reg (const uint32_t* x, uint32_t sp_val, uint32_t r)
{
  if (r == 0u)
    return 0u;
  if (r == 2u)
    return sp_val;
  return x[r];
}

static inline void
rv_set_reg (uint32_t* x, uint32_t r, uint32_t v)
{
  if (r != 0u && r != 2u)
    x[r] = v;
}

/* Inline 32-entry 2-way ASID Software TLB fast path (called with lock held). */
static inline bool
fast_tlb_rv_l (uint32_t va, unsigned size, bool write, uint32_t* val)
{
  if (tlb_g.tlb_active_ways == 0u)
    return false;
  uint32_t off = va & TLB_PAGE_MASK;
  if (off + size > TLB_PAGE_SIZE)
    return false;

  unsigned     cpu = tlb_port_cpu_id ();
  tlb_space_t* cur = tlb_port_current_space ();
  uint16_t     asid = cur ? cur->asid : 0u;
  uint32_t     vpn  = (va - tlb_g.cfg.window_base) >> TLB_PAGE_SHIFT;

  tlb_entry_t* e = tlb_lookup_l (cpu, asid, vpn);
  if (!e)
    return false;
  if (write && !(e->prot & TLB_PROT_WRITE))
    return false;
  if (!write && !(e->prot & TLB_PROT_READ))
    return false;

  uint8_t* p = e->base + off;
  e->pte->flags |= TLB_PTE_ACCESSED;
  if (write)
    {
      e->pte->flags |= TLB_PTE_DIRTY;
      if (size == 4u)
        memcpy (p, val, 4u);
      else if (size == 2u)
        {
          uint16_t v16 = (uint16_t)*val;
          memcpy (p, &v16, 2u);
        }
      else
        *p = (uint8_t)*val;
      tlb_excl_invalidate_l (va, size);
      tlb_g.st.writes++;
    }
  else
    {
      if (size == 4u)
        {
          uint32_t v32 = 0u;
          memcpy (&v32, p, 4u);
          *val = v32;
        }
      else if (size == 2u)
        {
          uint16_t v16 = 0u;
          memcpy (&v16, p, 2u);
          *val = v16;
        }
      else
        *val = *p;
      tlb_g.st.reads++;
    }
  return true;
}

static inline int
rv_mem_op_l (uint32_t va, unsigned size, bool write, uint32_t* val)
{
  if (fast_tlb_rv_l (va, size, write, val))
    return TLB_OK;
  return tlb_access_l (va, size, write, val);
}

/* Weak default: no code-VMEM arena in this build. */
__attribute__ ((weak)) int
tlb_code_fault_rv (uintptr_t pc, uint64_t mcause)
{
  (void)pc;
  (void)mcause;
  return 0;
}

/* Main RISC-V exception hook called by micro-os-plus-iii-riscv/src/trap.cpp. */
bool
riscv_trap_exception_hook (void* frame_void, uint64_t mcause, uint64_t mtval)
{
  (void)mtval;
  /* Code-VMEM trap-stub pages raise mcause 2 (illegal instruction; 0x0000
   * stub) or 3 (breakpoint).  Let the OS code manager install the page at
   * the same mepc first; returning true retries that same instruction. */
  if ((mcause == 2ull || mcause == 3ull) && frame_void != NULL)
    {
      const uint32_t mepc = *((const uint32_t*)frame_void); /* frame[0] */
      if (tlb_code_fault_rv ((uintptr_t)mepc, mcause) != 0)
        return true;
    }
  if (!tlb_g.ready || (mcause != 5ull && mcause != 7ull))
    return false;

  uint32_t* x      = (uint32_t*)frame_void;
  uint32_t  mepc   = x[0];
  uint32_t  sp_val = (uint32_t)(uintptr_t)frame_void + RV_CTX_SIZE_BYTES;
  uint16_t  h0     = *(const uint16_t*)(uintptr_t)mepc;

  uint32_t va       = 0u;
  uint32_t insn     = h0;
  uint32_t insn_len = 2u;
  bool     is_write = false;
  bool     is_amo   = false;
  bool     is_lr    = false;
  bool     is_sc    = false;
  bool     sign_ext = false;
  unsigned size     = 4u;
  uint32_t rd       = 0u;
  uint32_t rs2      = 0u;
  uint32_t f5       = 0u;

  if ((h0 & 3u) != 3u)
    {
      /* 16-bit RV32C compressed load/store. */
      uint32_t q  = h0 & 3u;
      uint32_t op = (h0 >> 13) & 7u;
      if (q == 0u && (op == 2u || op == 6u))
        {
          uint32_t rs1 = 8u + ((h0 >> 7) & 7u);
          uint32_t r2  = 8u + ((h0 >> 2) & 7u);
          uint32_t imm = (((h0 >> 6) & 1u) << 2) | (((h0 >> 10) & 7u) << 3)
                         | (((h0 >> 5) & 1u) << 6);
          va       = rv_get_reg (x, sp_val, rs1) + imm;
          is_write = (op == 6u);
          rd       = r2;
          rs2      = r2;
          size     = 4u;
        }
      else if (q == 2u && op == 2u)
        {
          uint32_t imm = (((h0 >> 4) & 7u) << 2) | (((h0 >> 12) & 1u) << 5)
                         | (((h0 >> 2) & 3u) << 6);
          va       = sp_val + imm;
          is_write = false;
          rd       = (h0 >> 7) & 31u;
          size     = 4u;
        }
      else if (q == 2u && op == 6u)
        {
          uint32_t imm = (((h0 >> 9) & 15u) << 2) | (((h0 >> 7) & 3u) << 6);
          va       = sp_val + imm;
          is_write = true;
          rs2      = (h0 >> 2) & 31u;
          size     = 4u;
        }
      else
        {
          return false;
        }
    }
  else
    {
      /* 32-bit RV32I / RV32A instruction. */
      uint16_t h1 = *(const uint16_t*)(uintptr_t)(mepc + 2u);
      insn        = (uint32_t)h0 | ((uint32_t)h1 << 16);
      insn_len    = 4u;
      uint32_t opc = insn & 0x7Fu;
      uint32_t f3  = (insn >> 12) & 7u;
      uint32_t rs1 = (insn >> 15) & 31u;
      rd           = (insn >> 7) & 31u;
      rs2          = (insn >> 20) & 31u;

      if (opc == 0x03u)
        {
          int32_t imm = sext32 (insn >> 20, 12u);
          va          = rv_get_reg (x, sp_val, rs1) + (uint32_t)imm;
          size        = (f3 == 0u || f3 == 4u) ? 1u
                                               : ((f3 == 1u || f3 == 5u) ? 2u : 4u);
          sign_ext    = (f3 == 0u || f3 == 1u);
          is_write    = false;
        }
      else if (opc == 0x23u)
        {
          uint32_t simm = ((insn >> 7) & 0x1Fu) | (((insn >> 25) & 0x7Fu) << 5);
          int32_t  imm  = sext32 (simm, 12u);
          va            = rv_get_reg (x, sp_val, rs1) + (uint32_t)imm;
          size          = (f3 == 0u) ? 1u : ((f3 == 1u) ? 2u : 4u);
          is_write      = true;
        }
      else if (opc == 0x2Fu && f3 == 2u)
        {
          f5       = (insn >> 27) & 0x1Fu;
          va       = rv_get_reg (x, sp_val, rs1);
          size     = 4u;
          is_lr    = (f5 == 0x02u);
          is_sc    = (f5 == 0x03u);
          is_amo   = (!is_lr && !is_sc);
          is_write = !is_lr;
        }
      else
        {
          return false;
        }
    }

  if (!tlb_in_window (va))
    return false;

  uint32_t s = tlb_port_lock ();
  tlb_g.st.faults++;
  int rc = TLB_OK;

  if (is_amo)
    {
      tlb_space_t* sp = tlb_port_current_space ();
      uint32_t     old_v = 0u;
      uint32_t     opv   = rv_get_reg (x, sp_val, rs2);
      tlb_port_unlock (s);
      rc = tlb_space_amo (sp, va, f5, opv, &old_v);
      if (rc == TLB_OK)
        {
          rv_set_reg (x, rd, old_v);
          x[0] = mepc + insn_len;
          return true;
        }
      s = tlb_port_lock ();
    }
  else if (is_lr)
    {
      uint32_t val = 0u;
      rc = rv_mem_op_l (va, 4u, false, &val);
      if (rc == TLB_OK)
        {
          tlb_excl_set_l (tlb_port_cpu_id (), va);
          rv_set_reg (x, rd, val);
          x[0] = mepc + insn_len;
          tlb_port_unlock (s);
          return true;
        }
    }
  else if (is_sc)
    {
      unsigned cpu = tlb_port_cpu_id ();
      if (tlb_excl_check_l (cpu, va))
        {
          uint32_t val = rv_get_reg (x, sp_val, rs2);
          rc           = rv_mem_op_l (va, 4u, true, &val);
          if (rc == TLB_OK)
            {
              rv_set_reg (x, rd, 0u);
              x[0] = mepc + insn_len;
              tlb_port_unlock (s);
              return true;
            }
        }
      else
        {
          rv_set_reg (x, rd, 1u);
          x[0] = mepc + insn_len;
          tlb_port_unlock (s);
          return true;
        }
    }
  else if (is_write)
    {
      uint32_t val = rv_get_reg (x, sp_val, rs2);
      rc           = rv_mem_op_l (va, size, true, &val);
      if (rc == TLB_OK)
        {
          x[0] = mepc + insn_len;
          tlb_port_unlock (s);
          return true;
        }
    }
  else
    {
      uint32_t val = 0u;
      rc           = rv_mem_op_l (va, size, false, &val);
      if (rc == TLB_OK)
        {
          if (sign_ext)
            val = (size == 1u) ? (uint32_t)sext32 (val & 0xFFu, 8u)
                               : (uint32_t)sext32 (val & 0xFFFFu, 16u);
          rv_set_reg (x, rd, val);
          x[0] = mepc + insn_len;
          tlb_port_unlock (s);
          return true;
        }
    }

  /* Fault (unmapped / guard / protect): record info & invoke segv_hook if set. */
  tlb_space_t* cur    = tlb_port_current_space ();
  tlb_last_fault.va   = va;
  tlb_last_fault.pc   = mepc;
  tlb_last_fault.insn = insn;
  tlb_last_fault.asid = cur ? cur->asid : 0u;
  tlb_last_fault.cpu  = (uint8_t)tlb_port_cpu_id ();
  tlb_last_fault.reason
      = (uint8_t)((rc == TLB_E_ACCESS)
                      ? TLB_FAULT_PROTECT
                      : ((rc == TLB_E_NOMEM) ? TLB_FAULT_NOMEM
                                             : TLB_FAULT_UNMAPPED));
  tlb_last_fault.write = is_write ? 1u : 0u;
  tlb_last_fault.size  = (uint8_t)size;

  tlb_segv_hook_t hook = tlb_g.cfg.segv_hook;
  void*           hctx = tlb_g.cfg.segv_ctx;
  tlb_port_unlock (s);

  if (hook && hook (&tlb_last_fault, hctx) != 0)
    {
      x[0] = mepc + insn_len;
      return true;
    }
  return false;
}

/* Stub for tlb_core.c (only called by ARM MemManage tlb_fault_dispatch). */
int
tlb_emulate_l (tlb_exc_t* x, uint32_t* frame, uint32_t sp_value, bool fp_ext,
               tlb_fault_info_t* info)
{
  (void)x;
  (void)frame;
  (void)sp_value;
  (void)fp_ext;
  (void)info;
  return TLB_E_FAULT;
}
