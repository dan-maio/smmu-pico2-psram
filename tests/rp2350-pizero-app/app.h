/*
 * app.h - shared interface for the RP2350-PiZero real-application MMU suite.
 */
#ifndef RP2350_PIZERO_APP_H_
#define RP2350_PIZERO_APP_H_

#include <smmu/smmu.h>

#include <stdbool.h>
#include <stdint.h>

/* Platform services (platform.cpp). */
bool platform_init (void);
void aprintf (const char* fmt, ...) __attribute__ ((format (printf, 1, 2)));
void app_exit (int code) __attribute__ ((noreturn));
uint32_t app_cycles (void);
uint32_t app_cpu_hz (void);
uint32_t app_us_from_cycles (uint32_t cyc);

/* Flash asset pack format (built by mkapppack.py). */
typedef struct app_pack_entry
{
  char name[16];
  uint32_t offset;
  uint32_t size;
  uint32_t crc32;
  uint32_t param;
} app_pack_entry_t;

typedef struct app_pack_header
{
  char magic[8];
  uint32_t count;
  uint32_t total;
  app_pack_entry_t e[];
} app_pack_header_t;

/* Watchpoint / fault-capture hook control (implemented in main.c). */
typedef void (*app_fault_cb_t) (const smmu_fault_info_t* info);
void app_set_fault_capture (bool skip, app_fault_cb_t cb);
uint32_t app_fault_capture_count (void);
smmu_fault_info_t app_fault_capture_last (void);

/* Shared virtual window partition (8 MB @ 0x60000000). */
#define APP_WIN_BASE       0x60000000u
#define APP_WIN_SIZE       (8u << 20)
#define APP_WIN_CANVAS_IN  (APP_WIN_BASE + 0x000000u) /* 2 MB: 1024x1024 RGB565 */
#define APP_WIN_CANVAS_OUT (APP_WIN_BASE + 0x200000u) /* 2 MB: 1024x1024 RGB565 */
#define APP_WIN_PACK_RO    (APP_WIN_BASE + 0x400000u) /* 1 MB: flash pack RO CoW */
#define APP_WIN_SCRATCH    (APP_WIN_BASE + 0x500000u) /* 1 MB: CoW overlay / watch */
#define APP_WIN_TENANT     (APP_WIN_BASE + 0x000000u) /* 6.25 MB/tenant (12.5 MB total) */
#define APP_WIN_SHARED_CAL (APP_WIN_BASE + 0x7E0000u) /* 64 KB: global RO calib */

/* The three real application suites. */
void app_compositor (const smmu_backend_t* flash_be, uint32_t pack_size);
void app_telemetry_db (const smmu_backend_t* flash_be, uint32_t pack_size);
void app_synth_watch (const smmu_backend_t* flash_be, uint32_t pack_size);

/* Minimal check counters. */
extern unsigned g_app_checks, g_app_failures;

#define APP_CHECK(cond)                                                      \
  do                                                                         \
    {                                                                        \
      g_app_checks++;                                                        \
      if (!(cond))                                                           \
        {                                                                    \
          g_app_failures++;                                                  \
          aprintf ("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                    \
    }                                                                        \
  while (0)

#define APP_CHECK_EQ(a, b)                                                   \
  do                                                                         \
    {                                                                        \
      uint32_t a_ = (uint32_t)(a), b_ = (uint32_t)(b);                       \
      g_app_checks++;                                                        \
      if (a_ != b_)                                                          \
        {                                                                    \
          g_app_failures++;                                                  \
          aprintf ("  FAIL %s:%d: %s == %s (0x%08lx != 0x%08lx)\n",          \
                   __FILE__, __LINE__, #a, #b, (unsigned long)a_,            \
                   (unsigned long)b_);                                       \
        }                                                                    \
    }                                                                        \
  while (0)

#endif /* RP2350_PIZERO_APP_H_ */
