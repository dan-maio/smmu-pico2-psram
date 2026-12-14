/*
 * test-insn.c - emulator coverage: every decoded instruction form, executed
 * against the window and checked against the same data read through the
 * kernel-side API. Hand-written assembly, so the encodings are the ones
 * named in each test.
 */

#include "test.h"

#include <smmu/smmu.h>

#include <string.h>

#define U32(x) ((uint32_t)(x))

static uint32_t W; /* base of the test area in the window */

static uint32_t
peek32 (uint32_t va)
{
  uint32_t v = 0xDEADBEEF;
  smmu_read (NULL, va, &v, 4);
  return v;
}

static void
poke32 (uint32_t va, uint32_t v)
{
  smmu_write (NULL, va, &v, 4);
}

static void
fill_pattern (uint32_t va, uint32_t words)
{
  for (uint32_t i = 0; i < words; ++i)
    poke32 (va + 4u * i, 0x11111111u * (i & 15u) ^ (i << 20));
}

static uint32_t
pattern (uint32_t i)
{
  return 0x11111111u * (i & 15u) ^ (i << 20);
}

/* ------------------------------------------------------------------------- */

static void
t_16bit (void)
{
  tprintf ("  16-bit loads and stores\n");
  uint32_t b = W + 0x100;
  poke32 (b + 0, 0x80FF7F01u);
  poke32 (b + 4, 0x12345678u);
  uint32_t r0, r1, r2, r3;

  /* LDR/LDRB/LDRH immediate (T1), low registers. */
  __asm__ volatile ("ldr  %0, [%4, #4]\n\t"
                    "ldrb %1, [%4, #1]\n\t"
                    "ldrh %2, [%4, #2]\n\t"
                    "ldrb %3, [%4, #3]\n\t"
                    : "=&l"(r0), "=&l"(r1), "=&l"(r2), "=&l"(r3)
                    : "l"(b)
                    : "memory");
  CHECK_EQ (r0, 0x12345678u);
  CHECK_EQ (r1, 0x7Fu);
  CHECK_EQ (r2, 0x80FFu);
  CHECK_EQ (r3, 0x80u);

  /* Register offset: LDRSB, LDRSH, LDRB, LDRH, LDR. */
  uint32_t one = 1, two = 2, three = 3;
  __asm__ volatile ("ldrsb %0, [%2, %3]\n\t"
                    "ldrsh %1, [%2, %4]\n\t"
                    : "=&l"(r0), "=&l"(r1)
                    : "l"(b), "l"(one), "l"(two)
                    : "memory");
  __asm__ volatile ("ldrsb %0, [%2, %3]\n\t"
                    "ldrh  %1, [%2, %4]\n\t"
                    : "=&l"(r2), "=&l"(r3)
                    : "l"(b), "l"(three), "l"(two)
                    : "memory");
  CHECK_EQ (r0, 0x7Fu);
  CHECK_EQ (r1, 0xFFFF80FFu);
  CHECK_EQ (r2, 0xFFFFFF80u);
  CHECK_EQ (r3, 0x80FFu);

  /* Register offset: LDR and LDRB. */
  uint32_t four = 4;
  __asm__ volatile ("ldr  %0, [%2, %3]\n\t"
                    "ldrb %1, [%2, %4]\n\t"
                    : "=&l"(r0), "=&l"(r1)
                    : "l"(b), "l"(four), "l"(three)
                    : "memory");
  CHECK_EQ (r0, 0x12345678u);
  CHECK_EQ (r1, 0x80u);

  /* Stores: STR, STRB, STRH immediate, and the register forms. */
  uint32_t v = 0xCAFEF00Du;
  uint32_t eight = 8;
  __asm__ volatile ("str  %0, [%1, #8]\n\t"
                    "strb %0, [%1, #12]\n\t"
                    "strh %0, [%1, #14]\n\t"
                    "str  %0, [%1, %2]\n\t" /* again at +8 */
                    :
                    : "l"(v), "l"(b), "l"(eight)
                    : "memory");
  CHECK_EQ (peek32 (b + 8), 0xCAFEF00Du);
  CHECK_EQ (peek32 (b + 12), 0xF00D000Du);

  uint32_t thirteen = 13, sixteen = 16;
  __asm__ volatile ("strb %0, [%2, %3]\n\t"
                    "strh %1, [%2, %4]\n\t"
                    :
                    : "l"(0xA5u), "l"(0xBEEFu), "l"(b), "l"(thirteen),
                      "l"(sixteen)
                    : "memory");
  CHECK_EQ (peek32 (b + 12), 0xF00DA50Du);
  CHECK_EQ (peek32 (b + 16) & 0xFFFFu, 0xBEEFu);
}

static void
t_32bit (void)
{
  tprintf ("  32-bit loads and stores, all addressing modes\n");
  uint32_t b = W + 0x1000;
  fill_pattern (b - 0x100, 0x200);
  uint32_t r0, r1, rb;

  /* imm12, high destination registers. */
  __asm__ volatile ("ldr.w r8, [%2, #4092]\n\t"
                    "mov %0, r8\n\t"
                    "ldr.w r11, [%2, #-4]\n\t"
                    "mov %1, r11\n\t"
                    : "=&r"(r0), "=&r"(r1)
                    : "r"(b - 0x100)
                    : "r8", "r11", "memory");
  CHECK_EQ (r0, 0); /* beyond the pattern: a zero-filled word */
  CHECK_EQ (r1, 0);              /* below: page 0 of W is zero */

  __asm__ volatile ("ldr.w %0, [%1, #16]" : "=r"(r0) : "r"(b) : "memory");
  CHECK_EQ (r0, pattern (0x40 + 4));

  /* imm8 negative offset, pre-index with write-back, post-index. */
  rb = b;
  __asm__ volatile ("ldr %0, [%1, #-8]" : "=r"(r0) : "r"(rb) : "memory");
  CHECK_EQ (r0, pattern (0x40 - 2));
  __asm__ volatile ("ldr %0, [%1, #8]!" : "=r"(r0), "+r"(rb)::"memory");
  CHECK_EQ (r0, pattern (0x42));
  CHECK_EQ (rb, b + 8);
  __asm__ volatile ("ldr %0, [%1], #-12" : "=r"(r0), "+r"(rb)::"memory");
  CHECK_EQ (r0, pattern (0x42));
  CHECK_EQ (rb, b - 4);
  __asm__ volatile ("ldrb %0, [%1, #1]!" : "=r"(r0), "+r"(rb)::"memory");
  CHECK_EQ (r0, (pattern (0x3F) >> 8) & 0xFF);
  CHECK_EQ (rb, b - 3);

  /* Shifted register. */
  uint32_t idx = 5;
  __asm__ volatile ("ldr.w %0, [%1, %2, lsl #2]"
                    : "=r"(r0)
                    : "r"(b), "r"(idx)
                    : "memory");
  CHECK_EQ (r0, pattern (0x45));
  __asm__ volatile ("ldrsh.w %0, [%1, %2, lsl #1]"
                    : "=r"(r0)
                    : "r"(b), "r"(idx)
                    : "memory");
  CHECK_EQ (r0, U32 ((int32_t)(int16_t)(pattern (0x42) >> 16)));

  /* Signed 32-bit forms with imm12. */
  poke32 (b + 0x20, 0x8000FF80u);
  __asm__ volatile ("ldrsb.w %0, [%2, #32]\n\t"
                    "ldrsh.w %1, [%2, #34]\n\t"
                    : "=&r"(r0), "=&r"(r1)
                    : "r"(b)
                    : "memory");
  CHECK_EQ (r0, 0xFFFFFF80u);
  CHECK_EQ (r1, 0xFFFF8000u);

  /* Unprivileged forms behave like the offset form here. */
  __asm__ volatile ("ldrt %0, [%1, #32]" : "=r"(r0) : "r"(b) : "memory");
  CHECK_EQ (r0, 0x8000FF80u);

  /* Stores: imm12, pre/post index, register, r12 and lr as source. */
  rb = b + 0x40;
  __asm__ volatile ("mov r12, %2\n\t"
                    "str.w r12, [%0, #0]\n\t"
                    "strh.w r12, [%0, #4]\n\t"
                    "strb r12, [%0, #8]!\n\t"
                    "str r12, [%0], #4\n\t"
                    "mov %1, %0\n\t"
                    : "+r"(rb), "=r"(r1)
                    : "r"(0x13572468u)
                    : "r12", "memory");
  CHECK_EQ (rb, b + 0x4C);
  CHECK_EQ (peek32 (b + 0x40), 0x13572468u);
  CHECK_EQ (peek32 (b + 0x44) & 0xFFFF, 0x2468u);
  CHECK_EQ (peek32 (b + 0x48), 0x13572468u);
}

static void
t_dual_multiple (void)
{
  tprintf ("  LDRD/STRD, LDM/STM (16- and 32-bit, IA/DB, write-back)\n");
  uint32_t b = W + 0x2000;
  uint32_t r0, r1, rb;

  rb = b;
  __asm__ volatile ("strd %2, %3, [%0, #8]!\n\t"
                    "ldrd %1, r12, [%0], #-8\n\t"
                    : "+r"(rb), "=&r"(r0)
                    : "r"(0xAAAA0001u), "r"(0xBBBB0002u)
                    : "r12", "memory");
  CHECK_EQ (rb, b);
  CHECK_EQ (r0, 0xAAAA0001u);
  CHECK_EQ (peek32 (b + 12), 0xBBBB0002u);

  /* 16-bit STMIA/LDMIA with write-back. */
  register uint32_t a0 __asm__ ("r0") = b + 0x40;
  register uint32_t a1 __asm__ ("r1") = 0x01010101u;
  register uint32_t a2 __asm__ ("r2") = 0x02020202u;
  register uint32_t a3 __asm__ ("r3") = 0x03030303u;
  __asm__ volatile ("stmia r0!, {r1, r2, r3}"
                    : "+l"(a0)
                    : "l"(a1), "l"(a2), "l"(a3)
                    : "memory");
  CHECK_EQ (a0, b + 0x4C);
  a0 = b + 0x40;
  __asm__ volatile ("ldmia r0!, {r1, r2, r3}"
                    : "+l"(a0), "=l"(a1), "=l"(a2), "=l"(a3)::"memory");
  CHECK_EQ (a0, b + 0x4C);
  CHECK_EQ (a1, 0x01010101u);
  CHECK_EQ (a2, 0x02020202u);
  CHECK_EQ (a3, 0x03030303u);

  /* 16-bit LDM with the base in the list: no write-back. */
  a0 = b + 0x40;
  __asm__ volatile ("ldmia r0, {r0, r1}" : "+l"(a0), "=l"(a1)::"memory");
  CHECK_EQ (a0, 0x01010101u);
  CHECK_EQ (a1, 0x02020202u);

  /* 32-bit STMDB/LDMIA with high registers. */
  rb = b + 0x100;
  __asm__ volatile ("mov r8, #8\n\t"
                    "mov r9, #9\n\t"
                    "mov r10, #10\n\t"
                    "mov r11, #11\n\t"
                    "mov r12, #12\n\t"
                    "stmdb %0!, {r8-r12}\n\t"
                    "mov r8, #0\n\t"
                    "mov r9, #0\n\t"
                    "mov r10, #0\n\t"
                    "mov r12, #0\n\t"
                    "ldmia.w %0, {r8-r10, r12}\n\t"
                    "add %1, r8, r9\n\t"
                    "add %1, %1, r10\n\t"
                    "add %1, %1, r12\n\t"
                    : "+r"(rb), "=r"(r0)
                    :
                    : "r8", "r9", "r10", "r11", "r12", "memory");
  CHECK_EQ (rb, b + 0x100 - 20);
  CHECK_EQ (r0, 8 + 9 + 10 + 11);
  CHECK_EQ (peek32 (b + 0x100 - 20), 8);
  CHECK_EQ (peek32 (b + 0x100 - 4), 12);

  /* LDMDB without write-back. */
  rb = b + 0x100;
  __asm__ volatile ("ldmdb %2, {%0, %1}"
                    : "=&r"(r0), "=&r"(r1)
                    : "r"(rb)
                    : "memory");
  CHECK_EQ (r0, 11);
  CHECK_EQ (r1, 12);
}

/* Whether a STREX to the window traps. Architecturally it is
 * IMPLEMENTATION DEFINED whether a store-exclusive that fails the monitor
 * check is checked by the MPU at all; QEMU fails it without any memory
 * access. Since the emulated LDREX returns through an exception, which
 * clears the local monitor, such a core never lets STREX reach the window. */
static int
strex_traps (void)
{
  uint32_t b = W + 0x3800, r0, st;
  smmu_stats_t s0, s1;
  smmu_get_stats (&s0);
  __asm__ volatile ("ldrex %0, [%2]\n\t"
                    "strex %1, %0, [%2]\n\t"
                    : "=&r"(r0), "=&r"(st)
                    : "r"(b)
                    : "memory");
  smmu_get_stats (&s1);
  return s1.faults - s0.faults == 2;
}

int g_strex_traps = -1;

static void
t_exclusive (void)
{
  tprintf ("  LDREX/STREX, LDA/STL, LDAEX/STLEX (word, half, byte)\n");
  uint32_t b = W + 0x3000;
  uint32_t r0, st;
  poke32 (b, 41);

  g_strex_traps = strex_traps ();
  if (!g_strex_traps)
    {
      tprintf ("  NOTE: STREX to the window does not trap on this core: "
               "exclusives\n        in the window are not supported "
               "(LDA/STL still are)\n");
      __asm__ volatile ("stl %1, [%2]\n\t"
                        "lda %0, [%2]\n\t"
                        : "=&r"(r0)
                        : "r"(0x5A5A5A5Au), "r"(b + 8)
                        : "memory");
      CHECK_EQ (r0, 0x5A5A5A5Au);
      __asm__ volatile ("stlb %1, [%2]\n\t"
                        "ldah %0, [%2]\n\t"
                        : "=&r"(r0)
                        : "r"(0x77u), "r"(b + 8)
                        : "memory");
      CHECK_EQ (r0, 0x5A77u);
      return;
    }

  __asm__ volatile ("ldrex %0, [%2]\n\t"
                    "add %0, %0, #1\n\t"
                    "strex %1, %0, [%2]\n\t"
                    : "=&r"(r0), "=&r"(st)
                    : "r"(b)
                    : "memory");
  CHECK_EQ (st, 0);
  CHECK_EQ (peek32 (b), 42);

  /* A store between LDREX and STREX cancels the reservation. */
  __asm__ volatile ("ldrex %0, [%2]\n\t"
                    "str %0, [%2, #4]\n\t" /* same 8-byte granule */
                    "strex %1, %0, [%2]\n\t"
                    : "=&r"(r0), "=&r"(st)
                    : "r"(b)
                    : "memory");
  CHECK_EQ (st, 1);

  /* A STREX to another address fails. */
  __asm__ volatile ("ldrex %0, [%2]\n\t"
                    "strex %1, %0, [%2, #16]\n\t"
                    : "=&r"(r0), "=&r"(st)
                    : "r"(b)
                    : "memory");
  CHECK_EQ (st, 1);

  /* smmu_clrex() (the context switch hook) cancels it too. */
  __asm__ volatile ("ldrex %0, [%1]" : "=r"(r0) : "r"(b) : "memory");
  smmu_clrex ();
  __asm__ volatile ("strex %0, %1, [%2]"
                    : "=&r"(st)
                    : "r"(r0), "r"(b)
                    : "memory");
  CHECK_EQ (st, 1);

  /* Byte and halfword exclusives. */
  __asm__ volatile ("ldrexb %0, [%2]\n\t"
                    "add %0, %0, #1\n\t"
                    "strexb %1, %0, [%2]\n\t"
                    : "=&r"(r0), "=&r"(st)
                    : "r"(b)
                    : "memory");
  CHECK_EQ (st, 0);
  CHECK_EQ (peek32 (b) & 0xFF, 43);
  __asm__ volatile ("ldrexh %0, [%2]\n\t"
                    "add %0, %0, #0x100\n\t"
                    "strexh %1, %0, [%2]\n\t"
                    : "=&r"(r0), "=&r"(st)
                    : "r"(b)
                    : "memory");
  CHECK_EQ (st, 0);
  CHECK_EQ (peek32 (b) & 0xFFFF, 0x12B);

  /* Acquire / release. */
  __asm__ volatile ("stl %1, [%2]\n\t"
                    "lda %0, [%2]\n\t"
                    : "=&r"(r0)
                    : "r"(0x5A5A5A5Au), "r"(b + 8)
                    : "memory");
  CHECK_EQ (r0, 0x5A5A5A5Au);
  __asm__ volatile ("stlb %1, [%2]\n\t"
                    "ldah %0, [%2]\n\t"
                    : "=&r"(r0)
                    : "r"(0x77u), "r"(b + 8)
                    : "memory");
  CHECK_EQ (r0, 0x5A77u);
  __asm__ volatile ("ldaex %0, [%2]\n\t"
                    "add %0, %0, #1\n\t"
                    "stlex %1, %0, [%2]\n\t"
                    : "=&r"(r0), "=&r"(st)
                    : "r"(b + 8)
                    : "memory");
  CHECK_EQ (st, 0);
  CHECK_EQ (peek32 (b + 8), 0x5A5A5A78u);
}

#if defined(__ARM_FP)
static void
t_fp (void)
{
  tprintf ("  VLDR/VSTR/VLDM/VSTM (s0-s15 in the frame, s16-s31 live)\n");
  uint32_t b = W + 0x4000;
  for (uint32_t i = 0; i < 16; ++i)
    poke32 (b + 4u * i, 0x3F800000u + i); /* 1.0f, and a bit more */
  uint32_t r0, r1, r2, r3;

  __asm__ volatile ("vldr s0, [%4]\n\t"
                    "vldr s17, [%4, #4]\n\t"
                    "vldr d2, [%4, #8]\n\t" /* s4, s5 */
                    "vmov %0, s0\n\t"
                    "vmov %1, s17\n\t"
                    "vmov %2, s4\n\t"
                    "vmov %3, s5\n\t"
                    : "=&r"(r0), "=&r"(r1), "=&r"(r2), "=&r"(r3)
                    : "r"(b)
                    : "s0", "s4", "s5", "s17", "memory");
  CHECK_EQ (r0, 0x3F800000u);
  CHECK_EQ (r1, 0x3F800001u);
  CHECK_EQ (r2, 0x3F800002u);
  CHECK_EQ (r3, 0x3F800003u);

  /* A float computed from emulated loads. */
  float f;
  __asm__ volatile ("vldr s14, [%1]\n\t"
                    "vadd.f32 s14, s14, s14\n\t"
                    "vmov %0, s14\n\t"
                    : "=r"(f)
                    : "r"(b)
                    : "s14", "memory");
  CHECK (f == 2.0f);

  uint32_t rb = b + 0x100;
  __asm__ volatile ("vmov s16, %1\n\t"
                    "vmov s3, %2\n\t"
                    "vstr s16, [%0, #-8]\n\t"
                    "vstr s3, [%0, #-4]\n\t"
                    "vstmia %0!, {s18-s21}\n\t"
                    :
                    "+r"(rb)
                    : "r"(0x11223344u), "r"(0x55667788u)
                    : "s3", "s16", "memory");
  CHECK_EQ (rb, b + 0x110);
  CHECK_EQ (peek32 (b + 0xF8), 0x11223344u);
  CHECK_EQ (peek32 (b + 0xFC), 0x55667788u);

  rb = b + 0x10;
  __asm__ volatile ("vldmdb %4!, {s8-s11}\n\t"
                    "vmov %0, s8\n\t"
                    "vmov %1, s11\n\t"
                    "vldmia %5, {d8-d9}\n\t" /* s16-s19 */
                    "vmov %2, s16\n\t"
                    "vmov %3, s19\n\t"
                    : "=&r"(r0), "=&r"(r1), "=&r"(r2), "=&r"(r3), "+r"(rb)
                    : "r"(b + 0x20)
                    : "s8", "s9", "s10", "s11", "s16", "s17", "s18", "s19",
                      "memory");
  CHECK_EQ (rb, b);
  CHECK_EQ (r0, 0x3F800000u);
  CHECK_EQ (r1, 0x3F800003u);
  CHECK_EQ (r2, 0x3F800008u);
  CHECK_EQ (r3, 0x3F80000Bu);
}
#endif

static int
target_fn (void)
{
  return 1234;
}

static void
t_control (void)
{
  tprintf ("  IT blocks, loads into PC, page-crossing unaligned access\n");
  uint32_t b = W + 0x5000;
  poke32 (b, 100);
  poke32 (b + 4, 200);
  uint32_t r0, r1;

  for (uint32_t c = 0; c < 2; ++c)
    {
      __asm__ volatile ("cmp %2, #0\n\t"
                        "ite eq\n\t"
                        "ldreq %0, [%3]\n\t"
                        "ldrne %0, [%3, #4]\n\t"
                        "add %1, %0, #1\n\t"
                        : "=&r"(r0), "=&r"(r1)
                        : "r"(c), "r"(b)
                        : "cc", "memory");
      CHECK_EQ (r0, c ? 200u : 100u);
      CHECK_EQ (r1, r0 + 1);
    }
  /* A four-instruction IT block, every slot faulting. */
  __asm__ volatile ("movs %0, #0\n\t"
                    "cmp %0, #0\n\t"
                    "itete eq\n\t"
                    "ldreq %0, [%2]\n\t"
                    "ldrne %0, [%2, #8]\n\t"
                    "ldreq %1, [%2, #4]\n\t"
                    "ldrne %1, [%2, #8]\n\t"
                    : "=&r"(r0), "=&r"(r1)
                    : "r"(b)
                    : "cc", "memory");
  CHECK_EQ (r0, 100);
  CHECK_EQ (r1, 200);

  /* LDR pc / LDM {.., pc}: branch through a pointer kept in the window. */
  poke32 (b + 8, U32 (&target_fn));
  int (*fp) (void) = *(int (*volatile*)(void))(b + 8); /* an emulated load */
  CHECK_EQ (fp (), 1234);
  __asm__ volatile ("adr r1, 1f\n\t"
                    "orr r1, r1, #1\n\t"
                    "str r1, [%1, #12]\n\t"
                    "movs %0, #0\n\t"
                    "ldr pc, [%1, #12]\n\t"
                    "movs %0, #1\n\t" /* skipped */
                    ".align 2\n"
                    "1:\n\t"
                    "adds %0, %0, #2\n\t"
                    : "=&l"(r0)
                    : "l"(b)
                    : "r1", "cc", "memory");
  CHECK_EQ (r0, 2);
  __asm__ volatile ("adr r2, 2f\n\t"
                    "orr r2, r2, #1\n\t"
                    "str r2, [%1, #20]\n\t"
                    "movs r1, #7\n\t"
                    "str r1, [%1, #16]\n\t"
                    "movs %0, #0\n\t"
                    "add r3, %1, #16\n\t"
                    "ldmia.w r3, {r1, pc}\n\t"
                    "movs %0, #1\n\t"
                    ".align 2\n"
                    "2:\n\t"
                    "adds %0, r1, #3\n\t"
                    : "=&l"(r0)
                    : "l"(b)
                    : "r1", "r2", "r3", "cc", "memory");
  CHECK_EQ (r0, 10);

  /* Unaligned word and halfword across a page boundary. */
  uint32_t ps = 1u << 12; /* at least 4 KB apart: crosses any page size */
  uint32_t edge = W + 4 * ps - 2;
  poke32 (edge - 2, 0x44332211u);
  poke32 (edge + 2, 0x88776655u);
  __asm__ volatile ("ldr %0, [%2]\n\t"
                    "ldrh %1, [%2, #1]\n\t"
                    : "=&r"(r0), "=&r"(r1)
                    : "r"(edge)
                    : "memory");
  CHECK_EQ (r0, 0x66554433u);
  CHECK_EQ (r1, 0x5544u);
  __asm__ volatile ("str %0, [%1]" ::"r"(0xA1B2C3D4u), "r"(edge) : "memory");
  CHECK_EQ (peek32 (edge - 2), 0xC3D42211u);
  CHECK_EQ (peek32 (edge + 2), 0x8877A1B2u);
}

static volatile uint32_t isr_value;
static volatile uint32_t isr_addr;

void
PendSV_Handler (void)
{
  isr_value = *(volatile uint32_t*)isr_addr; /* emulated inside a handler */
  *(volatile uint32_t*)(isr_addr + 4) = isr_value + 1;
}

static void
t_contexts (void)
{
  tprintf ("  fault from a handler, with PRIMASK set, and on the PSP\n");
  uint32_t b = W + 0x6000;
  poke32 (b, 0x600DF00Du);

  /* From PendSV. */
  isr_addr = b;
  *(volatile uint32_t*)0xE000ED04u = 1u << 28; /* ICSR.PENDSVSET */
  __asm__ volatile ("dsb\n\tisb" ::: "memory");
  CHECK_EQ (isr_value, 0x600DF00Du);
  CHECK_EQ (peek32 (b + 4), 0x600DF00Eu);

  /* With PRIMASK set: escalates to HardFault, emulated just the same. */
  smmu_stats_t s0, s1;
  smmu_get_stats (&s0);
  uint32_t r0;
  __asm__ volatile ("cpsid i\n\t"
                    "ldr %0, [%1]\n\t"
                    "str %0, [%1, #8]\n\t"
                    "cpsie i\n\t"
                    : "=&r"(r0)
                    : "r"(b)
                    : "memory");
  smmu_get_stats (&s1);
  CHECK_EQ (r0, 0x600DF00Du);
  CHECK_EQ (s1.escalated - s0.escalated, 2);
  CHECK_EQ (peek32 (b + 8), 0x600DF00Du);

  /* On the process stack (thread mode, SPSEL = 1). */
  static uint64_t pstack[128];
  uint32_t top = U32 (&pstack[128]);
  __asm__ volatile ("mrs r12, control\n\t"
                    "msr psp, %2\n\t"
                    "orr r3, r12, #2\n\t"
                    "msr control, r3\n\t"
                    "isb\n\t"
                    "ldr %0, [%1]\n\t"
                    "add %0, %0, #1\n\t"
                    "str %0, [%1, #12]\n\t"
                    "msr control, r12\n\t"
                    "isb\n\t"
                    : "=&r"(r0)
                    : "r"(b), "r"(top)
                    : "r3", "r12", "memory");
  CHECK_EQ (r0, 0x600DF00Eu);
  CHECK_EQ (peek32 (b + 12), 0x600DF00Eu);
}

static void
t_c_code (void)
{
  tprintf ("  ordinary C through a window pointer\n");
  typedef struct node
  {
    struct node* next;
    uint32_t key;
    uint16_t small;
    int8_t tiny;
    double d;
  } node_t;
  node_t* nodes = (node_t*)(W + 0x8000);
  for (int i = 0; i < 64; ++i)
    {
      nodes[i].next = (i < 63) ? &nodes[i + 1] : NULL;
      nodes[i].key = (uint32_t)i * 2654435761u;
      nodes[i].small = (uint16_t)i;
      nodes[i].tiny = (int8_t)-i;
      nodes[i].d = i * 0.5;
    }
  uint32_t sum = 0;
  int count = 0;
  double dsum = 0;
  int tsum = 0;
  for (node_t* n = nodes; n != NULL; n = n->next)
    {
      sum += n->key + n->small;
      tsum += n->tiny;
      dsum += n->d;
      ++count;
    }
  uint32_t ref = 0;
  for (int i = 0; i < 64; ++i)
    ref += (uint32_t)i * 2654435761u + (uint32_t)i;
  CHECK_EQ (count, 64);
  CHECK_EQ (sum, ref);
  CHECK_EQ (tsum, -2016);
  CHECK (dsum == 1008.0);

  /* memcpy/memset/strcpy from the C library, into and out of the window. */
  char* s = (char*)(W + 0x9001);
  strcpy (s, "software mmu");
  CHECK_EQ (strlen (s), 12);
  char local[32];
  memcpy (local, s, 13);
  CHECK (strcmp (local, "software mmu") == 0);
  memset ((void*)(W + 0x9100), 0x5C, 100);
  CHECK_EQ (peek32 (W + 0x9100 + 96), 0x5C5C5C5Cu);
  CHECK_EQ (peek32 (W + 0x9100 + 100), 0);
}

/* Cost of one emulated access, the translation cache hit case. */
static void
t_timing (void)
{
  if (tcpu_hz () == 0)
    return;
  uint32_t b = W + 0x7000;
  poke32 (b, 1);
  const uint32_t n = 1000;
  uint32_t t, r0;

  /* Baseline: the same loop on SRAM. */
  static volatile uint32_t sram_word;
  t = tcycles ();
  for (uint32_t i = 0; i < n; ++i)
    __asm__ volatile ("ldr %0, [%1]" : "=l"(r0) : "l"(&sram_word) : "memory");
  uint32_t base = tcycles () - t;

  t = tcycles ();
  for (uint32_t i = 0; i < n; ++i)
    __asm__ volatile ("ldr %0, [%1]" : "=l"(r0) : "l"(b) : "memory");
  tprint_time ("  emulated LDR", tcycles () - t - base, n);
#if defined(SMMU_PROFILE)
  {
    extern volatile uint32_t smmu_prof[8];
    uint32_t t0;
    __asm__ volatile ("ldr r12, =0xE0001004\n\t"
                      "ldr %0, [r12]\n\t"
                      "ldr %1, [%2]\n\t"
                      : "=&r"(t0), "=&r"(r0)
                      : "r"(b)
                      : "r12", "memory");
    uint32_t t9 = tcycles ();
    tprintf ("  profile: entry->dispatch %lu, checks %lu, lock %lu, "
             "emulate %lu, unlock %lu, clear %lu, return %lu\n",
             (unsigned long)(smmu_prof[0] - t0),
             (unsigned long)(smmu_prof[1] - smmu_prof[0]),
             (unsigned long)(smmu_prof[2] - smmu_prof[1]),
             (unsigned long)(smmu_prof[3] - smmu_prof[2]),
             (unsigned long)(smmu_prof[4] - smmu_prof[3]),
             (unsigned long)(smmu_prof[5] - smmu_prof[4]),
             (unsigned long)(t9 - smmu_prof[5]));
  }
#endif
  t = tcycles ();
  for (uint32_t i = 0; i < n; ++i)
    __asm__ volatile ("str %0, [%1]" ::"l"(i), "l"(b) : "memory");
  tprint_time ("  emulated STR", tcycles () - t - base, n);
  t = tcycles ();
  for (uint32_t i = 0; i < n; ++i)
    __asm__ volatile ("ldrd %0, r12, [%1]" : "=r"(r0) : "r"(b) : "r12", "memory");
  tprint_time ("  emulated LDRD", tcycles () - t - base, n);
  t = tcycles ();
  for (uint32_t i = 0; i < n; ++i)
    __asm__ volatile ("cpsid i\n\tldr %0, [%1]\n\tcpsie i"
                      : "=l"(r0)
                      : "l"(b)
                      : "memory");
  tprint_time ("  emulated LDR, PRIMASK set (HardFault)",
               tcycles () - t - base, n);
#if defined(__ARM_FP)
  t = tcycles ();
  for (uint32_t i = 0; i < n; ++i)
    __asm__ volatile ("vldr s0, [%0]" ::"r"(b) : "s0", "memory");
  tprint_time ("  emulated VLDR (FP registers saved)", tcycles () - t - base,
               n);
#endif
  (void)r0;
}

void
test_insn (uint32_t win)
{
  tprintf ("\n[insn] emulator coverage\n");
  W = win;
  int r = smmu_map (smmu_global_space (), W, 0x10000, SMMU_PROT_RW,
                    SMMU_MAP_ANON, NULL, NULL, 0);
  CHECK_EQ (r, SMMU_OK);
  smmu_stats_t st;
  smmu_reset_stats ();

  t_16bit ();
  t_32bit ();
  t_dual_multiple ();
  t_exclusive ();
#if defined(__ARM_FP)
  t_fp ();
#endif
  t_control ();
  t_contexts ();
  t_c_code ();
  t_timing ();

  smmu_get_stats (&st);
  tprintf ("  %lu faults emulated (%lu escalated, %lu FP), %lu page-ins\n",
           (unsigned long)st.faults, (unsigned long)st.escalated,
           (unsigned long)st.fp, (unsigned long)st.page_ins);
  CHECK_EQ (st.segv, 0);
  CHECK_EQ (smmu_unmap (smmu_global_space (), W, 0x10000), SMMU_OK);
}
