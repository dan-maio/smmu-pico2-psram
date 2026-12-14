/*
 * test.h - a minimal test harness over semihosting (QEMU or a debugger).
 */
#ifndef TEST_H_
#define TEST_H_

#include <stdint.h>

/* Provided by the platform. */
void tprintf (const char* fmt, ...) __attribute__ ((format (printf, 1, 2)));
void test_exit (int code) __attribute__ ((noreturn));
uint32_t tcycles (void); /* free-running cycle counter, 0 if none */
uint32_t tcpu_hz (void); /* 0 if tcycles() is not available */

/* The suites. */
void test_insn (uint32_t win); /* 64 KB of the window, unmapped */
void test_api (uint32_t win);  /* 64 KB of the window, unmapped */
struct smmu_backend;
/* be: read the pack through this backend (NULL: copy from pack directly). */
void scenario_assets (uint32_t win_ro, uint32_t win_cow, const void* pack,
                      uint32_t pack_size, const struct smmu_backend* be);
void scenario_bigdata (uint32_t win, uint32_t size);

/* Segv recording for the tests: when g_segv_skip is set the test's
 * smmu_segv_hook() records the fault and skips the access. */
#include <smmu/smmu.h>
extern volatile int g_segv_skip;
extern volatile unsigned g_segv_count;
extern smmu_fault_info_t g_segv_last;

/* Print a duration in cycles, with microseconds when the clock is known. */
void tprint_time (const char* what, uint32_t cycles, uint32_t count);

extern unsigned g_checks, g_failures;

#define CHECK(cond)                                                          \
  do                                                                         \
    {                                                                        \
      g_checks++;                                                            \
      if (!(cond))                                                           \
        {                                                                    \
          g_failures++;                                                      \
          tprintf ("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                    \
    }                                                                        \
  while (0)

#define CHECK_EQ(a, b)                                                       \
  do                                                                         \
    {                                                                        \
      uint32_t a_ = (uint32_t)(a), b_ = (uint32_t)(b);                       \
      g_checks++;                                                            \
      if (a_ != b_)                                                          \
        {                                                                    \
          g_failures++;                                                      \
          tprintf ("  FAIL %s:%d: %s == %s (0x%08lx != 0x%08lx)\n",          \
                   __FILE__, __LINE__, #a, #b, (unsigned long)a_,            \
                   (unsigned long)b_);                                       \
        }                                                                    \
    }                                                                        \
  while (0)

#endif /* TEST_H_ */
