/*
 * rv_decode.h - decoder of RISC-V loads, stores and atomics (RV32I, A, C and
 *               Zcb), shared by the RISC-V root's trap emulator
 *               (tlb_emulate_rv.c) and the RISC-V guest supervisor (rv_sup.c).
 *
 * Header only, no dependencies: it fills rv_mem_insn_t from the instruction
 * at a trapped PC and the saved registers x[0..31] (x[0] is taken as 0).
 */

#ifndef TLB_SMMU_RV_DECODE_H_
#define TLB_SMMU_RV_DECODE_H_

#include <stdbool.h>
#include <stdint.h>

enum
{
  RV_OP_LOAD,
  RV_OP_STORE,
  RV_OP_LR,
  RV_OP_SC,
  RV_OP_AMO
};

typedef struct rv_mem_insn
{
  uint32_t insn; /* the instruction (16-bit ones: the low half) */
  uint32_t va;   /* effective address */
  uint8_t  len;  /* 2 or 4 bytes */
  uint8_t  op;   /* RV_OP_* */
  uint8_t  size; /* 1, 2 or 4 bytes */
  uint8_t  sext; /* sign-extend the loaded value */
  uint8_t  rd;   /* destination register (loads, atomics) */
  uint8_t  rs2;  /* source register (stores, SC, AMO) */
  uint8_t  f5;   /* funct5 of an atomic */
} rv_mem_insn_t;

static inline int32_t
rv_sext (uint32_t v, unsigned bits)
{
  const uint32_t m = 1u << (bits - 1u);
  return (int32_t)((v ^ m) - m);
}

/* Decode the instruction at pc; x: the saved registers, sp: x2. False if it
 * is not a load, store or atomic. */
static inline bool
rv_decode_mem (uint32_t pc, const uint32_t* x, uint32_t sp, rv_mem_insn_t* d)
{
#define RV_X(r) ((r) == 0u ? 0u : (r) == 2u ? sp : x[(r)])
  const uint32_t h = *(const uint16_t*)(uintptr_t)pc;
  d->insn          = h;
  d->len           = 2u;
  d->op            = RV_OP_LOAD;
  d->size          = 4u;
  d->sext          = 0u;
  d->rd            = 0u;
  d->rs2           = 0u;
  d->f5            = 0u;

  if ((h & 3u) != 3u)
    {
      const uint32_t op = (h >> 13) & 7u;
      if ((h & 3u) == 0u)
        {
          const uint32_t r1 = 8u + ((h >> 7) & 7u), r2 = 8u + ((h >> 2) & 7u);
          uint32_t       imm;
          d->rd = d->rs2 = (uint8_t)r2;
          if (op == 2u || op == 6u) /* c.lw, c.sw */
            {
              imm   = (((h >> 6) & 1u) << 2) | (((h >> 10) & 7u) << 3)
                      | (((h >> 5) & 1u) << 6);
              d->op = (op == 6u) ? RV_OP_STORE : RV_OP_LOAD;
            }
          else if (op == 4u) /* Zcb */
            {
              const uint32_t b0 = (h >> 6) & 1u, b1 = (h >> 5) & 1u;
              switch ((h >> 10) & 7u)
                {
                case 0u: /* c.lbu */
                  d->size = 1u;
                  imm     = b0 | (b1 << 1);
                  break;
                case 1u: /* c.lhu, c.lh */
                  d->size = 2u;
                  d->sext = (uint8_t)b0;
                  imm     = b1 << 1;
                  break;
                case 2u: /* c.sb */
                  d->size = 1u;
                  d->op   = RV_OP_STORE;
                  imm     = b0 | (b1 << 1);
                  break;
                case 3u: /* c.sh */
                  if (b0)
                    return false;
                  d->size = 2u;
                  d->op   = RV_OP_STORE;
                  imm     = b1 << 1;
                  break;
                default:
                  return false;
                }
            }
          else
            return false;
          d->va = RV_X (r1) + imm;
          return true;
        }
      if ((h & 3u) == 2u && op == 2u) /* c.lwsp */
        {
          d->rd = (uint8_t)((h >> 7) & 31u);
          d->va = sp + ((((h >> 4) & 7u) << 2) | (((h >> 12) & 1u) << 5)
                        | (((h >> 2) & 3u) << 6));
          return d->rd != 0u;
        }
      if ((h & 3u) == 2u && op == 6u) /* c.swsp */
        {
          d->op  = RV_OP_STORE;
          d->rs2 = (uint8_t)((h >> 2) & 31u);
          d->va  = sp + ((((h >> 9) & 15u) << 2) | (((h >> 7) & 3u) << 6));
          return true;
        }
      return false;
    }

  const uint32_t i   = h | ((uint32_t) * (const uint16_t*)(uintptr_t)(pc + 2u) << 16);
  const uint32_t f3  = (i >> 12) & 7u;
  const uint32_t rs1 = (i >> 15) & 31u;
  d->insn            = i;
  d->len             = 4u;
  d->rd              = (uint8_t)((i >> 7) & 31u);
  d->rs2             = (uint8_t)((i >> 20) & 31u);
  switch (i & 0x7Fu)
    {
    case 0x03u: /* lb, lh, lw, lbu, lhu */
      if (f3 == 3u || f3 > 5u)
        return false;
      d->size = (uint8_t)(1u << (f3 & 3u));
      d->sext = f3 < 2u;
      d->va   = RV_X (rs1) + (uint32_t)rv_sext (i >> 20, 12u);
      return true;
    case 0x23u: /* sb, sh, sw */
      if (f3 > 2u)
        return false;
      d->op   = RV_OP_STORE;
      d->size = (uint8_t)(1u << f3);
      d->va   = RV_X (rs1)
              + (uint32_t)rv_sext (((i >> 7) & 31u) | ((i >> 25) << 5), 12u);
      return true;
    case 0x2Fu: /* lr.w, sc.w, amo*.w */
      if (f3 != 2u)
        return false;
      d->f5 = (uint8_t)(i >> 27);
      d->op = (d->f5 == 2u) ? RV_OP_LR : (d->f5 == 3u) ? RV_OP_SC : RV_OP_AMO;
      d->va = RV_X (rs1);
      return true;
    default:
      return false;
    }
#undef RV_X
}

/* The value a load leaves in its register. */
static inline uint32_t
rv_load_ext (const rv_mem_insn_t* d, uint32_t v)
{
  if (d->size == 4u)
    return v;
  if (d->sext)
    return (uint32_t)rv_sext (v & ((1u << (8u * d->size)) - 1u), 8u * d->size);
  return v & ((1u << (8u * d->size)) - 1u);
}

/* An amo*.w: the new memory value. */
static inline uint32_t
rv_amo_op (uint32_t f5, uint32_t old, uint32_t v)
{
  switch (f5)
    {
    case 0x00u: return old + v;
    case 0x01u: return v;
    case 0x04u: return old ^ v;
    case 0x08u: return old | v;
    case 0x0Cu: return old & v;
    case 0x10u: return ((int32_t)old < (int32_t)v) ? old : v;
    case 0x14u: return ((int32_t)old > (int32_t)v) ? old : v;
    case 0x18u: return (old < v) ? old : v;
    case 0x1Cu: return (old > v) ? old : v;
    default: return old;
    }
}

#endif /* TLB_SMMU_RV_DECODE_H_ */
