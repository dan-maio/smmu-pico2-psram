/*
 * smmu-emulate.c - the fault entry and the Thumb-2 load/store emulator.
 *
 * Emulated (docs/SOFTWARE-MMU.md, section 5.7):
 *   16-bit: LDR/STR/LDRB/STRB/LDRH/STRH (immediate, register, SP-relative),
 *           LDRSB/LDRSH (register), LDM/STM
 *   32-bit: LDR/STR/LDRB/STRB/LDRH/STRH/LDRSB/LDRSH with 12-bit immediate,
 *           8-bit immediate (offset, pre-index, post-index, unprivileged
 *           T forms) and shifted register; LDRD/STRD (all index modes);
 *           LDM/STM IA and DB with write-back; LDREX/STREX (word, byte,
 *           halfword); LDA/STL, LDAEX/STLEX (word, byte, halfword);
 *           VLDR/VSTR (single, double); VLDM/VSTM (single, double)
 *   Loads into PC (LDR pc, LDM {..., pc}) branch.
 *   PLD/PLI never fault.
 */

#include "smmu-internal.h"

#include <string.h>

#define G smmu_g

/* System control registers. */
#define REG32(a) (*(volatile uint32_t*)(a))
#define REG8(a) (*(volatile uint8_t*)(a))
#define SCB_CFSR 0xE000ED28u
#define SCB_HFSR 0xE000ED2Cu
#define SCB_MMFAR 0xE000ED34u
#define MMFSR_DACCVIOL (1u << 1)
#define MMFSR_MMARVALID (1u << 7)
#define HFSR_FORCED (1u << 30)

#if defined(SMMU_PROFILE)
volatile uint32_t smmu_prof[8];
#define PROF(n) (smmu_prof[n] = *(volatile uint32_t*)0xE0001004u)
#else
#define PROF(n) ((void)0)
#endif

/* ------------------------------------------------------------------------- */

typedef struct emu
{
  smmu_exc_t* x;
  uint32_t* f; /* stacked r0-r3, r12, lr, pc, xpsr [, s0-s15, fpscr] */
  uint32_t sp_value;
  bool fp_ext;
  bool branched;
  bool bad_reg; /* write-back to SP/PC requested: not supported */
  smmu_fault_info_t* info;
  int reason; /* first unresolved fault, 0 = none */
} emu_t;

static uint32_t
get_reg (emu_t* e, unsigned r)
{
  switch (r)
    {
    case 0:
    case 1:
    case 2:
    case 3:
      return e->f[r];
    case 12:
      return e->f[4];
    case 13:
      return e->sp_value;
    case 14:
      return e->f[5];
    case 15:
      return e->f[6] + 4u;
    default:
      return e->x->r4_r11[r - 4u];
    }
}

static void
set_reg (emu_t* e, unsigned r, uint32_t v)
{
  switch (r)
    {
    case 0:
    case 1:
    case 2:
    case 3:
      e->f[r] = v;
      break;
    case 12:
      e->f[4] = v;
      break;
    case 13:
      e->bad_reg = true;
      break;
    case 14:
      e->f[5] = v;
      break;
    case 15:
      e->f[6] = v & ~1u;
      e->branched = true;
      break;
    default:
      e->x->r4_r11[r - 4u] = v;
      break;
    }
}

#if defined(__ARM_FP)
/* s0-s15 of a context with an FP frame are read from the frame: it is the
 * architectural copy (it is what exception return restores), while the
 * handler's live registers need not hold them (measured on the RP2350). */
static uint32_t
get_s (emu_t* e, unsigned i)
{
  if (e->fp_ext && i < 16u)
    return e->f[8u + i];
  return e->x->s[i];
}

static void
set_s (emu_t* e, unsigned i, uint32_t v)
{
  e->x->s[i] = v;
  if (e->fp_ext && i < 16u)
    e->f[8u + i] = v; /* reloaded from the frame on exception return */
}
#endif

/* One memory access; reports the first failure through e->reason. */
static uint32_t
mem (emu_t* e, uint32_t va, unsigned size, bool write, uint32_t v)
{
  if (e->reason != 0)
    return 0;
  int r = smmu_in_window (va) ? smmu_access_l (va, size, write, &v)
                              : SMMU_E_FAULT;
  if (r == SMMU_OK)
    return v;

  smmu_fault_info_t* in = e->info;
  in->va = va;
  in->write = write;
  in->reason = (uint8_t)(r == SMMU_E_ACCESS  ? SMMU_FAULT_PROT
                         : r == SMMU_E_IO    ? SMMU_FAULT_IO
                         : r == SMMU_E_NOMEM ? SMMU_FAULT_NOMEM
                                             : SMMU_FAULT_UNMAPPED);
  G.st.segv++;
  if (smmu_segv_hook (in) != SMMU_SEGV_SKIP)
    e->reason = in->reason;
  return 0;
}

static uint32_t
extend (uint32_t v, unsigned size, bool sign)
{
  if (!sign)
    return v;
  if (size == 1)
    return (uint32_t)(int32_t)(int8_t)v;
  if (size == 2)
    return (uint32_t)(int32_t)(int16_t)v;
  return v;
}

static void
single (emu_t* e, bool load, unsigned size, bool sign, unsigned rt,
        uint32_t addr)
{
  if (load)
    set_reg (e, rt, extend (mem (e, addr, size, false, 0), size, sign));
  else
    (void)mem (e, addr, size, true, get_reg (e, rt));
}

static void
multiple (emu_t* e, bool load, unsigned rn, uint32_t list, bool db, bool wb)
{
  unsigned n = (unsigned)__builtin_popcount (list);
  uint32_t base = get_reg (e, rn);
  uint32_t addr = db ? base - 4u * n : base;
  uint32_t loaded_pc = 0;
  bool has_pc = false;
  for (unsigned r = 0; r < 16u; ++r)
    {
      if ((list & (1u << r)) == 0)
        continue;
      if (load)
        {
          uint32_t v = mem (e, addr, 4, false, 0);
          if (r == 15u)
            {
              loaded_pc = v;
              has_pc = true;
            }
          else
            set_reg (e, r, v);
        }
      else
        (void)mem (e, addr, 4, true, get_reg (e, r));
      addr += 4u;
    }
  if (wb && !(load && (list & (1u << rn))))
    set_reg (e, rn, db ? base - 4u * n : base + 4u * n);
  if (has_pc)
    set_reg (e, 15, loaded_pc);
}

/* ------------------------------------------------------------------------- */

static bool
decode16 (emu_t* e, uint16_t hw1)
{
  unsigned top5 = hw1 >> 11;
  unsigned rt = hw1 & 7u, rn = (hw1 >> 3) & 7u;
  unsigned imm5 = (hw1 >> 6) & 31u;

  switch (top5)
    {
    case 0x0C: /* STR (imm) */
    case 0x0D: /* LDR (imm) */
      single (e, top5 & 1u, 4, false, rt, get_reg (e, rn) + imm5 * 4u);
      return true;
    case 0x0E: /* STRB */
    case 0x0F: /* LDRB */
      single (e, top5 & 1u, 1, false, rt, get_reg (e, rn) + imm5);
      return true;
    case 0x10: /* STRH */
    case 0x11: /* LDRH */
      single (e, top5 & 1u, 2, false, rt, get_reg (e, rn) + imm5 * 2u);
      return true;
    case 0x12: /* STR SP-relative */
    case 0x13: /* LDR SP-relative */
      single (e, top5 & 1u, 4, false, (hw1 >> 8) & 7u,
              get_reg (e, 13) + (hw1 & 0xFFu) * 4u);
      return true;
    case 0x18: /* STM */
    case 0x19: /* LDM */
      {
        unsigned base = (hw1 >> 8) & 7u;
        multiple (e, top5 & 1u, base, hw1 & 0xFFu, false, true);
        return true;
      }
    default:
      break;
    }

  if ((hw1 & 0xF000u) == 0x5000u) /* register offset */
    {
      static const uint8_t size[8] = { 4, 2, 1, 1, 4, 2, 1, 2 };
      static const uint8_t load[8] = { 0, 0, 0, 1, 1, 1, 1, 1 };
      static const uint8_t sign[8] = { 0, 0, 0, 1, 0, 0, 0, 1 };
      unsigned op = (hw1 >> 9) & 7u;
      unsigned rm = (hw1 >> 6) & 7u;
      single (e, load[op], size[op], sign[op], rt,
              get_reg (e, rn) + get_reg (e, rm));
      return true;
    }
  return false;
}

static bool
decode32 (emu_t* e, uint16_t hw1, uint16_t hw2)
{
  unsigned rn = hw1 & 15u;

  /* Load/store single: 1111 100S Axx L Rn. */
  if ((hw1 & 0xFE00u) == 0xF800u)
    {
      unsigned s = (hw1 >> 8) & 1u, a = (hw1 >> 7) & 1u;
      unsigned sz = (hw1 >> 5) & 3u, l = (hw1 >> 4) & 1u;
      unsigned rt = hw2 >> 12;
      if (sz == 3u || (s && (!l || sz == 2u)) || rn == 15u)
        return false;
      if (l && rt == 15u && sz < 2u)
        return true; /* PLD/PLI: a hint, nothing to do */
      unsigned size = 1u << sz;
      uint32_t base = get_reg (e, rn);
      if (a)
        {
          single (e, l, size, s, rt, base + (hw2 & 0x0FFFu));
          return true;
        }
      if (hw2 & 0x0800u)
        {
          uint32_t imm = hw2 & 0xFFu;
          bool p = (hw2 & 0x0400u) != 0, u = (hw2 & 0x0200u) != 0;
          bool w = (hw2 & 0x0100u) != 0;
          uint32_t oa = u ? base + imm : base - imm;
          single (e, l, size, s, rt, p ? oa : base);
          if (w)
            set_reg (e, rn, oa);
          return true;
        }
      if ((hw2 & 0x0FC0u) == 0)
        {
          uint32_t off = get_reg (e, hw2 & 15u) << ((hw2 >> 4) & 3u);
          single (e, l, size, s, rt, base + off);
          return true;
        }
      return false;
    }

  /* Load/store dual, exclusive, acquire/release: 1110 100P U1WL Rn. */
  if ((hw1 & 0xFE40u) == 0xE840u)
    {
      unsigned p = (hw1 >> 8) & 1u, u = (hw1 >> 7) & 1u;
      unsigned w = (hw1 >> 5) & 1u, l = (hw1 >> 4) & 1u;
      unsigned rt = hw2 >> 12;
      uint32_t base = get_reg (e, rn);
      unsigned cpu = smmu_port_cpu_id ();

      if (p || w) /* LDRD/STRD */
        {
          unsigned rt2 = (hw2 >> 8) & 15u;
          uint32_t imm = (hw2 & 0xFFu) * 4u;
          uint32_t oa = u ? base + imm : base - imm;
          uint32_t addr = p ? oa : base;
          if (l)
            {
              uint32_t v1 = mem (e, addr, 4, false, 0);
              uint32_t v2 = mem (e, addr + 4u, 4, false, 0);
              set_reg (e, rt, v1);
              set_reg (e, rt2, v2);
            }
          else
            {
              (void)mem (e, addr, 4, true, get_reg (e, rt));
              (void)mem (e, addr + 4u, 4, true, get_reg (e, rt2));
            }
          if (w)
            set_reg (e, rn, oa);
          return true;
        }

      if (!u) /* LDREX / STREX (word) */
        {
          uint32_t addr = base + (hw2 & 0xFFu) * 4u;
          if (l)
            {
              set_reg (e, rt, mem (e, addr, 4, false, 0));
              smmu_excl_set_l (cpu, addr);
            }
          else
            {
              unsigned rd = (hw2 >> 8) & 15u;
              if (smmu_excl_check_l (cpu, addr))
                {
                  (void)mem (e, addr, 4, true, get_reg (e, rt));
                  set_reg (e, rd, 0);
                  G.st.excl_ok++;
                }
              else
                {
                  set_reg (e, rd, 1);
                  G.st.excl_fail++;
                }
            }
          return true;
        }

      /* op3: byte/halfword exclusives, acquire/release. */
      unsigned op3 = (hw2 >> 4) & 15u;
      unsigned size;
      bool excl;
      switch (op3)
        {
        case 0x4:
          size = 1, excl = true;
          break; /* LDREXB / STREXB */
        case 0x5:
          size = 2, excl = true;
          break; /* LDREXH / STREXH */
        case 0x8:
          size = 1, excl = false;
          break; /* LDAB / STLB */
        case 0x9:
          size = 2, excl = false;
          break; /* LDAH / STLH */
        case 0xA:
          size = 4, excl = false;
          break; /* LDA / STL */
        case 0xC:
          size = 1, excl = true;
          break; /* LDAEXB / STLEXB */
        case 0xD:
          size = 2, excl = true;
          break; /* LDAEXH / STLEXH */
        case 0xE:
          size = 4, excl = true;
          break; /* LDAEX / STLEX */
        default:
          return false; /* TBB/TBH and the rest */
        }
      /* The lock already orders every emulated access, so acquire and
       * release need nothing more. */
      if (l)
        {
          set_reg (e, rt, mem (e, base, size, false, 0));
          if (excl)
            smmu_excl_set_l (cpu, base);
        }
      else if (!excl)
        (void)mem (e, base, size, true, get_reg (e, rt));
      else
        {
          unsigned rd = hw2 & 15u;
          if (smmu_excl_check_l (cpu, base))
            {
              (void)mem (e, base, size, true, get_reg (e, rt));
              set_reg (e, rd, 0);
              G.st.excl_ok++;
            }
          else
            {
              set_reg (e, rd, 1);
              G.st.excl_fail++;
            }
        }
      return true;
    }

  /* LDM/STM: 1110 100 op 0 W L Rn; op 01 = IA, 10 = DB. */
  if ((hw1 & 0xFE40u) == 0xE800u)
    {
      unsigned op = (hw1 >> 7) & 3u;
      if (op != 1u && op != 2u)
        return false;
      multiple (e, (hw1 >> 4) & 1u, rn, hw2 & 0xDFFFu, op == 2u,
                (hw1 >> 5) & 1u);
      return true;
    }

#if defined(__ARM_FP)
  /* VLDR/VSTR/VLDM/VSTM: 1110 110P UDWL Rn | Vd 101x imm8. */
  if ((hw1 & 0xFE00u) == 0xEC00u) /* 0xEC.. and 0xED.. */
    {
      if ((hw2 & 0x0E00u) != 0x0A00u)
        return false;
      unsigned p = (hw1 >> 8) & 1u, u = (hw1 >> 7) & 1u;
      unsigned d = (hw1 >> 6) & 1u, w = (hw1 >> 5) & 1u;
      unsigned l = (hw1 >> 4) & 1u;
      bool dbl = (hw2 & 0x0100u) != 0;
      unsigned vd = (hw2 >> 12) & 15u;
      unsigned first = dbl ? 2u * ((d << 4) | vd) : ((vd << 1) | d);
      uint32_t imm8 = hw2 & 0xFFu;
      uint32_t base = rn == 15u ? (get_reg (e, 15) & ~3u) : get_reg (e, rn);
      G.st.fp++;

      if (p && !w) /* VLDR / VSTR */
        {
          uint32_t addr = u ? base + imm8 * 4u : base - imm8 * 4u;
          unsigned words = dbl ? 2u : 1u;
          if (first + words > 32u)
            return false;
          for (unsigned i = 0; i < words; ++i)
            {
              if (l)
                set_s (e, first + i, mem (e, addr + 4u * i, 4, false, 0));
              else
                (void)mem (e, addr + 4u * i, 4, true, get_s (e, first + i));
            }
          return true;
        }
      if ((!p && u) || (p && !u && w)) /* VLDM/VSTM IA or DB */
        {
          unsigned words = dbl ? (imm8 & ~1u) : imm8;
          if (words == 0 || first + words > 32u)
            return false;
          uint32_t addr = p ? base - imm8 * 4u : base;
          for (unsigned i = 0; i < words; ++i)
            {
              if (l)
                set_s (e, first + i, mem (e, addr + 4u * i, 4, false, 0));
              else
                (void)mem (e, addr + 4u * i, 4, true, get_s (e, first + i));
            }
          if (w)
            set_reg (e, rn, p ? base - imm8 * 4u : base + imm8 * 4u);
          return true;
        }
      return false; /* 64-bit core transfers, VLLDM/VLSTM */
    }
#endif

  return false;
}

/* Advance ITSTATE after an instruction that completed in an IT block. */
static void
it_advance (uint32_t* xpsr)
{
  uint32_t it = ((*xpsr >> 25) & 3u) | ((*xpsr >> 8) & 0xFCu);
  if (it == 0)
    return;
  if ((it & 7u) == 0)
    it = 0;
  else
    it = (it & 0xE0u) | ((it << 1) & 0x1Fu);
  *xpsr = (*xpsr & ~(0x06000000u | 0x0000FC00u)) | ((it & 3u) << 25)
          | ((it & 0xFCu) << 8);
}

int
smmu_emulate_l (smmu_exc_t* x, uint32_t* frame, uint32_t sp_value,
                bool fp_ext, smmu_fault_info_t* info)
{
  emu_t e = { 0 };
  e.x = x;
  e.f = frame;
  e.sp_value = sp_value;
  e.fp_ext = fp_ext;
  e.info = info;

  uint32_t pc = frame[6];
  uint16_t hw1 = *(const uint16_t*)pc;
  bool wide = (hw1 >> 11) >= 0x1Du;
  uint16_t hw2 = wide ? *(const uint16_t*)(pc + 2u) : 0;
  info->pc = pc;
  info->insn[0] = hw1;
  info->insn[1] = hw2;

  bool ok = wide ? decode32 (&e, hw1, hw2) : decode16 (&e, hw1);
  if (!ok || e.bad_reg)
    return SMMU_FAULT_UNSUPPORTED;
  if (e.reason != 0)
    return e.reason;

  if (e.branched)
    {
      /* A load into PC may only end an IT block: ITSTATE is cleared. */
      frame[7] &= ~(0x06000000u | 0x0000FC00u);
    }
  else
    {
      frame[6] = pc + (wide ? 4u : 2u);
      it_advance (&frame[7]);
    }
  return 0;
}

/* ------------------------------------------------------------------------- */

/* The common case, fully inline: one LDR/STR/LDRB/STRB/LDRH/STRH/LDRSB/
 * LDRSH with an immediate or register offset and no write-back, inside one
 * page, that hits this core's translation cache. Anything else returns
 * false and goes to the general emulator. On the RP2350 RAM-exec images the
 * instruction fetch shares the S-AHB with the data, so the instruction
 * count is what matters: this path is about half the general one. */
static inline __attribute__ ((always_inline)) bool
fast_l (smmu_exc_t* x, uint32_t* f, smmu_tlb_t* t, smmu_space_t* cur)
{
  uint32_t pc = f[6];
  uint32_t hw1 = *(const uint16_t*)pc;
  uint32_t* r4_11 = x->r4_r11;
  uint32_t addr, rt, size, load, sign = 0, len;

#define LOWREG(n) ((n) < 4u ? f[(n)] : r4_11[(n) - 4u])
#define ANYREG(n) ((n) < 4u ? f[(n)] : (n) == 12u ? f[4] : r4_11[(n) - 4u])
  if ((hw1 >> 11) < 0x1Du)
    {
      uint32_t top5 = hw1 >> 11, rn = (hw1 >> 3) & 7u;
      rt = hw1 & 7u;
      if (top5 >= 0x0Cu && top5 <= 0x11u)
        {
          /* STR/LDR, STRB/LDRB, STRH/LDRH (immediate). */
          size = (top5 < 0x0Eu) ? 4u : (top5 < 0x10u) ? 1u : 2u;
          load = top5 & 1u;
          addr = LOWREG (rn) + ((hw1 >> 6) & 31u) * size;
        }
      else if ((hw1 & 0xF000u) == 0x5000u)
        {
          /* Register offset: STR STRH STRB LDRSB LDR LDRH LDRB LDRSH
           * sizes:           4   2    1    1     4   2    1    2
           * 2-bit table (0 stands for 4): 10 01 10 00 01 01 10 00 = 0x9858. */
          uint32_t op = (hw1 >> 9) & 7u, rm = (hw1 >> 6) & 7u;
          size = (0x9858u >> (op * 2u)) & 3u;
          if (size == 0u)
            size = 4u;
          load = op >= 3u;
          sign = op == 3u || op == 7u;
          addr = LOWREG (rn) + LOWREG (rm);
        }
      else
        return false;
      len = 2;
    }
  else
    {
      if ((hw1 & 0xFE00u) != 0xF800u)
        return false;
      uint32_t hw2 = *(const uint16_t*)(pc + 2u);
      uint32_t rn = hw1 & 15u, sz = (hw1 >> 5) & 3u;
      load = (hw1 >> 4) & 1u;
      sign = (hw1 >> 8) & 1u;
      rt = hw2 >> 12;
      if (sz == 3u || (sign && (!load || sz == 2u)) || rn >= 13u || rt >= 13u)
        return false;
      uint32_t base = ANYREG (rn);
      if (hw1 & 0x80u)
        addr = base + (hw2 & 0x0FFFu); /* imm12 */
      else if ((hw2 & 0x0F00u) == 0x0C00u)
        addr = base - (hw2 & 0xFFu); /* negative imm8, no write-back */
      else if ((hw2 & 0x0F00u) == 0x0E00u)
        addr = base + (hw2 & 0xFFu); /* LDRT/STRT */
      else if ((hw2 & 0x0FC0u) == 0 && (hw2 & 15u) < 13u)
        {
          uint32_t rm = hw2 & 15u;
          uint32_t off = ANYREG (rm);
          addr = base + (off << ((hw2 >> 4) & 3u));
        }
      else
        return false;
      size = 1u << sz;
      len = 4;
    }
#undef LOWREG

  uint32_t vpn = (addr - G.cfg.window_base) >> G.cfg.page_shift;
  if (!t->valid || t->vpn != vpn || t->space != cur
      || (addr - G.cfg.window_base) >= G.cfg.window_size
      || (addr & G.pmask) + size > G.psize
      || (t->prot & (load ? SMMU_PROT_READ : SMMU_PROT_WRITE)) == 0)
    return false;

  uint8_t* p = t->base + (addr & G.pmask);
  if (load)
    {
      uint32_t v;
      if (size == 4u)
        memcpy (&v, p, 4);
      else if (size == 2u)
        {
          uint16_t h;
          memcpy (&h, p, 2);
          v = sign ? (uint32_t)(int32_t)(int16_t)h : h;
        }
      else
        v = sign ? (uint32_t)(int32_t)(int8_t)*p : *p;
      if (rt < 4u)
        f[rt] = v;
      else if (rt == 12u)
        f[4] = v;
      else
        r4_11[rt - 4u] = v;
      t->pte->flags |= SMMU_PTE_ACCESSED;
      G.st.reads++;
    }
  else
    {
      uint32_t v = ANYREG (rt);
      if (size == 4u)
        memcpy (p, &v, 4);
      else if (size == 2u)
        {
          uint16_t h = (uint16_t)v;
          memcpy (p, &h, 2);
        }
      else
        *p = (uint8_t)v;
      t->pte->flags |= SMMU_PTE_ACCESSED | SMMU_PTE_DIRTY;
      for (unsigned c = 0; c < SMMU_MAX_CPUS; ++c)
        if (G.excl[c].valid && G.excl[c].va <= addr + size - 1u
            && addr <= G.excl[c].va + 7u)
          G.excl[c].valid = 0;
      G.st.writes++;
    }
#undef ANYREG
  f[6] = pc + len;
  it_advance (&f[7]);
  return true;
}

int
smmu_fault_dispatch (smmu_exc_t* x)
{
  PROF (0);
  /* Ours only if: a data access violation with a valid address in the
   * window, and, for a HardFault, an escalated one. */
  uint32_t mmfsr = REG32 (SCB_CFSR) & 0xFFu;
  if ((mmfsr & (MMFSR_MMARVALID | MMFSR_DACCVIOL))
      != (MMFSR_MMARVALID | MMFSR_DACCVIOL))
    return 1;
  uint32_t mmfar = REG32 (SCB_MMFAR);
  if (!G.ready || !smmu_in_window (mmfar))
    return 1;
  if (x->kind != 0 && (REG32 (SCB_HFSR) & HFSR_FORCED) == 0)
    return 1;
  uint32_t er = x->exc_return;
  if ((er & (1u << 5)) == 0)
    return 1; /* additional state context (Secure -> Non-secure): no */
  uint32_t* frame = (uint32_t*)((er & (1u << 2)) ? x->psp : x->msp);
  uint32_t ipsr = frame[7] & 0x1FFu;
  if (ipsr == 3u || ipsr == 4u)
    return 1; /* a fault inside a fault handler: a bug, not ours */

  PROF (1);
  uint32_t s = smmu_port_lock ();
  PROF (2);
  G.st.faults++;
  if (x->kind != 0)
    G.st.escalated++;

  unsigned cpu = smmu_port_cpu_id ();
  if (fast_l (x, frame, &G.tlb[cpu], smmu_port_current_space ()))
    {
      PROF (3);
      smmu_port_unlock (s);
    }
  else
    {
      bool fp_ext = (er & (1u << 4)) == 0;
      uint32_t fsize = fp_ext ? 0x68u : 0x20u;
      if (frame[7] & (1u << 9))
        fsize += 4u; /* the stack was realigned */
      smmu_fault_info_t info = { 0 };
      info.cpu = (uint8_t)cpu;
      int reason
          = smmu_emulate_l (x, frame, (uint32_t)frame + fsize, fp_ext, &info);
      PROF (3);
      smmu_port_unlock (s);
      if (reason != 0)
        {
          info.reason = (uint8_t)reason;
          if (info.va == 0)
            info.va = mmfar;
          smmu_last_fault = info;
          smmu_port_panic (&info, reason == SMMU_FAULT_UNSUPPORTED
                                      ? "smmu: instruction not emulated"
                                      : "smmu: unresolved fault");
        }
    }
  PROF (4);

  REG8 (SCB_CFSR) = 0xFFu; /* clear MMFSR (write one to clear) */
  if (x->kind != 0)
    REG32 (SCB_HFSR) = HFSR_FORCED;
  PROF (5);
  return 0;
}
