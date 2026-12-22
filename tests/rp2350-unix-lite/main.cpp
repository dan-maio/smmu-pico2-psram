/*
 * main.cpp - RP2350-UnixLite: Native 250 MHz Dual-Core POSIX/Unix-Lite OS
 *            on µOS++ IIIe SMP + libtlb_smmu.a + FAT32 + PIC Dynamic Loader.
 *
 * Features:
 *   - Real FAT32 filesystem on MBR Partition 1 (29 GB) coexisting safely over
 *     SPI1 with 1 GB microSD swap on MBR Partition 2 (cleaned at boot!)
 *   - Dynamic PIC userland binary loader (reads /hello-arm.elf, /vmem-arm.elf from
 *     FAT32 into executable SRAM slots -> full 250 MHz native execution!)
 *   - Per-process isolated 256 MB virtual address spaces (distinct ASIDs)
 *     bound to µOS++ IIIe SMP threads across Core 0 and Core 1
 *   - Standard C++ new[]/delete[] & C malloc()/free() >= 8 KB routed into
 *     256 MB VRAM + microSD swap + automatic guard pages
 *   - Interactive UART0 shell (`rp2350-arm:/# ` or `rp2350-riscv:/# `) + automated boot verification
 *
 * One source, two roots (rp2350-unix-mixt/shell.sh --root arm|riscv):
 *   - ARM root   (arm-none-eabi):   2x Cortex-M33 µOS++ SMP; RISC-V .ELF apps
 *     run on Core 1 switched to Hazard3 (rv_sup guest supervisor).
 *   - RISC-V root (riscv-none-elf): 2x Hazard3 µOS++ SMP; ARM .ELF apps run
 *     on Core 1 switched to Cortex-M33 (arm_sup guest supervisor).
 *   Every app is an .ELF (a relocatable object, main (argc, argv) with
 *   libunix), placed and linked at exec by SCL's scl::reloc.
 *   No thread is ever pinned: while Core 1 runs the guest ISA it is taken out
 *   of scheduling (scheduler::cpu_online (1, false)); every thread keeps
 *   AFF=0+1 and Core 0 runs them all until Core 1 comes back.
 */

#if defined(__riscv)
#define ROOT_RV 1
#else
#define ROOT_RV 0
#endif

#if !ROOT_RV
#include <cmsis_device.h>
#endif

#include <cmsis-plus/rtos/os.h>
#include <cmsis-plus/estd/memory_resource> /* the µOS++ API of apps */

#if ROOT_RV
#include <multicore.hpp>
#include <rp2350.hpp>
#include <uart.hpp>
#else
#include <bsp/multicore.hpp>
#include <bsp/rp2350.hpp>
#include <bsp/uart.hpp>
#endif

#include <tlb_smmu/port.h>
#include <tlb_smmu/uos_smp.h>
#include <tlb_smmu/flash_rp2350.h>
#include <tlb_smmu/code_vmem.h>

#include "fat32.h"
#include "rv_sup/rv_bridge.h" /* the same mailbox serves both guests */
#include "unix_abi.h"
/* SCL's scl::reloc loads .ELF apps (ET_REL objects, docs/cpp_apps_design.md). */
#include <span>
#include <string_view>
#include <cmath>
#include <strings.h>
#include <new>
#include <type_traits>
#include <optional>
#include "reloc/reloc-loader.hpp"
#include "loader/byte-source.hpp"
#include "loader/sources/memory-byte-source.hpp"
#include "scl/log.h"
#include "scl/os-hooks.h"
#include "scl/unwind-exidx.h"
#include "os_config.h" /* generated from os_config.json (cmake/os-config.cmake) */

static uint32_t crc32_ieee (const uint8_t* data, uint32_t len);

#if ROOT_RV
#include "seed_apps_rv.h"
#include "../rp2350-unix-mixt/shared/arm_sup_exports.h"
#else
#include "seed_apps.h"
#include "../rp2350-unix-mixt/shared/rv_sup_exports.h"
#endif

/* Native ISA = the root's; guest ISA = what Core 1 switches to on demand. */
#if ROOT_RV
#define ROOT_NAME        "RISC-V"
#define SHELL_PROMPT     "rp2350-riscv:/# "
#define NATIVE_ARCH      "RV32"
#define GUEST_ARCH       "ARM"
#define NATIVE_CPU       "Hazard3 RV32"
#define GUEST_CPU        "ARM Cortex-M33"
#define ENTRY_ISA_BIT    0u   /* RISC-V: plain address */
#define ARCHSEL_NATIVE   0x3u /* both cores Hazard3 */
#define ARCHSEL_GUEST    0x1u /* Core 0 Hazard3, Core 1 Cortex-M33 */
#define GUEST_SUP_BIN    g_seed_arm_sup_bin
#define GUEST_SUP_BASE   0x2007A000u /* arm_sup.ld */
#define GUEST_SUP_MAGIC  0x41524D33u /* "ARM3" */
#define relaunch_core1_native tlb_uos_smp_relaunch_core1_rv
#else
#define ROOT_NAME        "ARM"
#define SHELL_PROMPT     "rp2350-arm:/# "
#define NATIVE_ARCH      "ARM"
#define GUEST_ARCH       "RV32"
#define NATIVE_CPU       "ARM Cortex-M33"
#define GUEST_CPU        "Hazard3 RV32"
#define ENTRY_ISA_BIT    1u   /* Thumb */
#define ARCHSEL_NATIVE   0x0u /* both cores Cortex-M33 */
#define ARCHSEL_GUEST    0x2u /* Core 0 Cortex-M33, Core 1 Hazard3 */
#define GUEST_SUP_BIN    g_seed_rv_sup_bin
#define GUEST_SUP_BASE   RV_SUP_BASE
#define GUEST_SUP_MAGIC  RV_SUP_ALIVE_MAGIC
#define relaunch_core1_native tlb_uos_smp_relaunch_core1_arm
#endif
#define GUEST_BRIDGE RV_BRIDGE

/* The same FAT32 app set on both roots; the tests name apps by role:
 * N_* run natively on the root's ISA, G_* on the Core 1 guest. */
#define A_HELLO "hello-arm.elf"
#define A_HELLO_LOG "HELLO.LOG"
#define A_QUIET "quiet-arm.elf"
#define A_CASE "case-arm.elf"
#define A_SMP "smp-arm.elf"
#define A_PROD "prod-arm.elf"
#define A_CONS "cons-arm.elf"
#define A_VMEM "vmem-arm.elf"
#define R_HELLO "hello-riscv.elf"
#define R_HELLO_LOG "HELLORV.LOG"
#define R_QUIET "quiet-riscv.elf"
#define R_CASE "case-riscv.elf"
#define R_SMP "smp-riscv.elf"
#define R_PROD "prod-riscv.elf"
#define R_CONS "cons-riscv.elf"
#define R_VMEM "vmem-riscv.elf"
#if ROOT_RV
#define N_HELLO R_HELLO
#define N_HELLO_LOG R_HELLO_LOG
#define N_QUIET R_QUIET
#define N_CASE R_CASE
#define N_SMP R_SMP
#define N_PROD R_PROD
#define N_CONS R_CONS
#define N_VMEM R_VMEM
#define G_HELLO A_HELLO
#define G_HELLO_LOG A_HELLO_LOG
#define G_CASE A_CASE
#define G_PROD A_PROD
#define G_CONS A_CONS
#define G_VMEM A_VMEM
#else
#define N_HELLO A_HELLO
#define N_HELLO_LOG A_HELLO_LOG
#define N_QUIET A_QUIET
#define N_CASE A_CASE
#define N_SMP A_SMP
#define N_PROD A_PROD
#define N_CONS A_CONS
#define N_VMEM A_VMEM
#define G_HELLO R_HELLO
#define G_HELLO_LOG R_HELLO_LOG
#define G_CASE R_CASE
#define G_PROD R_PROD
#define G_CONS R_CONS
#define G_VMEM R_VMEM
#endif

/* Memory barriers: data (mb) and before running freshly loaded code (sync_i). */
static inline void
cpu_mb (void)
{
#if ROOT_RV
  __asm__ volatile ("fence rw, rw" ::: "memory");
#else
  __asm__ volatile ("dmb" ::: "memory");
#endif
}

static inline void
cpu_sync_i (void)
{
#if ROOT_RV
  __asm__ volatile ("fence rw, rw\n\tfence.i" ::: "memory");
#else
  __asm__ volatile ("dsb sy\n\tisb" ::: "memory");
#endif
}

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
#include <initializer_list>

using namespace os::rtos;


#ifndef INTERACTIVE_SHELL
#define INTERACTIVE_SHELL 0
#endif

extern "C"
{
  void     aprintf (const char* fmt, ...);
  void     app_exit (int code);
  uint32_t app_cycles (void);
  uint32_t app_cpu_hz (void);
#if ROOT_RV
  unsigned port_cpu_id (void);
#else
  uint32_t port_cpu_id (void);
#endif
  void     port_smp_ipi (unsigned cpu);
}

/* -------------------------------------------------------------------------
 * Dynamic On-Demand Per-App Virtual Terminal Multiplexer (UART0)
 *
 * Completely decoupled from CPU count!
 *   - Channel '0' is always the Root Kernel/Shell (`rp2350-arm:/# ` / `rp2350-riscv:/# `).
 *   - Apps start with NO terminal (`tty_ch = 0`). The first time an app calls
 *     sys->puts()/put_hex()/put_dec(), the kernel dynamically allocates a free
 *     channel '1'..'8' and emits an open control frame:
 *       `\x1eO<ch><pid>:<name>\x1f`
 *   - All threads of that app (on Core 0 or Core 1) stream on `\x1e<ch><data>\x1f`.
 *   - On process exit, if a channel was opened, the kernel emits:
 *       `\x1eC<ch><exit_hex>\x1f`
 *   - Headless apps (that never print) open ZERO terminals!
 *   - Default is `mux off` (plain UART0 for ./shell.sh, test-shell.py, xfer.py).
 * ------------------------------------------------------------------------- */

static volatile bool g_mux_mode = false;
static tlb_sd_info_t g_sd_info;
constexpr unsigned   kMaxAppTtys = 8u;
static mutex         s_tty_mtx{ "tty" };
static uint32_t      s_tty_mask = 0u; /* bit (ch-1) set when channel ch is open */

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

/* One SRAM arena for the TLB frames and the process pool
 * (docs/dynamic_design.md 5.1): the TLB uses every 4 KB frame of it that
 * no pool block covers, and lends the pool the frames under each block it
 * takes (evicting their pages first); it always keeps FRAMES_MIN_KB. */
/* With the executable code arena enabled, one 4 KB page of the shared
 * SRAM arena is the code manager's staging buffer (Flash/SD -> SRAM ->
 * cached PSRAM arena). The default build (arena off) is unchanged. */
#if CODE_ARENA_PAGES > 0
constexpr uint32_t kCodeStageBytes = 4096u;
#else
constexpr uint32_t kCodeStageBytes = 0u;
#endif
constexpr uint32_t kArenaBytes  = (FRAMES_KB + SRAM_POOL_KB) * 1024u - kCodeStageBytes;
constexpr uint32_t kArenaFrames = kArenaBytes >> 12;
constexpr uint32_t kFloorFrames = FRAMES_MIN_KB >> 2;
static_assert (kArenaFrames <= TLB_MAX_FRAMES, "os_config.json: frames_kb + sram_pool_kb above TLB_MAX_FRAMES x 4 KB");
static uint8_t s_sram[kArenaBytes] __attribute__ ((aligned (4096)));
#if CODE_ARENA_PAGES > 0
static uint8_t s_code_stage[CODE_VMEM_PAGE_SIZE] __attribute__ ((aligned (8)));
#endif

/* 16 MB linker-placed kernel VRAM scratch array (.vram_bss, 0 B SRAM at boot). */
TLB_VRAM_BSS static uint32_t g_kbuf_vram[4u << 20];

static fat32_vol_t g_fs;
static mutex       s_fs_mtx{ "fs" };
static int         s_pass = 0;
static int         s_fail = 0;
static int         s_skip = 0;
char               g_last_fail[160];
char               g_current_check[160];
uint32_t           g_check_seq;

static void
check (bool cond, const char* msg)
{
  g_check_seq++;
  std::snprintf (g_current_check, sizeof g_current_check, "%s", msg);
  if (cond)
    s_pass++;
  else
    {
      s_fail++;
      std::snprintf (g_last_fail, sizeof g_last_fail, "%s", msg);
      aprintf ("  [FAIL] %s\n", msg);
    }
}

/* Set when a group that runs a VMEM app (heavy swap) has run. */
static bool s_swap_apps_ran = false;

/* Is NAME one of the apps built into this image (CMake APPS/EXTRA_APPS)? */
static bool
seed_has (const char* name)
{
  for (unsigned i = 0u; i != SEED_NAPPS; ++i) /* != : no warning when 0 */
    if (std::strcmp (g_seed_apps[i].name, name) == 0)
      return true;
  return false;
}

/* The self-test runs a group of N checks only if all its apps are in the
 * image; otherwise the N checks are counted as skipped. */
static bool
need (int n, const char* what, std::initializer_list<const char*> apps)
{
  for (const char* a : apps)
    if (!seed_has (a))
      {
        s_skip += n;
        aprintf ("  [SKIP] %s: %s not in the image (%d checks)\n", what, a, n);
        return false;
      }
  return true;
}

/* -------------------------------------------------------------------------
 * Process table (max_procs concurrent unpinned SMP slots: the bookkeeping;
 * each process's memory is a block of the SRAM pool)
 * ------------------------------------------------------------------------- */

/* PSRAM_SWAP_MB_STR is generated by cmake/os-config.cmake from
 * TLB_PSRAM_SWAP_OFF (8 MB minus the swap offset). */
/* The process descriptor pool has an explicit interrupt/trap-safe upper
 * bound (MAX_PROC_SLOTS, 16), but admission is decided at run time from
 * the resources actually free: descriptor block, SRAM pool, TLB space /
 * thread binds, library window, guest mailbox task and code-arena span.
 * MAX_PROCS is only an optional compatibility cap (0 = no cap). */
constexpr unsigned kMaxProcSlots     = MAX_PROC_SLOTS;
constexpr unsigned kProcAdmitCap     = MAX_PROCS;
static_assert (kMaxProcSlots <= TLB_MAX_SPACES,
               "process slots: one TLB address space per live process");
/* Threads of a process: [0] its main thread, [1] its second thread (sys
 * thread_create), [2..] the threads it creates through the µOS++ API (ARM
 * root, native .ELF apps; os_config.json uos_threads_per_proc). Each is
 * bound to the process's TLB space: libtlb_smmu has TLB_MAX_THREAD_BINDS
 * thread binds (os_config.cmake: max_proc_slots x (2 + uos_threads_per_proc)). */
#if ROOT_RV
constexpr unsigned kMaxThreadsPerProc = 2u;
#else
constexpr unsigned kMaxThreadsPerProc = 2u + UOS_THREADS_PER_PROC;
#endif
static_assert (kMaxProcSlots * kMaxThreadsPerProc <= TLB_MAX_THREAD_BINDS,
               "os_config.cmake: libtlb_smmu needs a thread bind for every thread of every process");
/* A native app's heap grows by up to kHeapGrowRegions more blocks, the
 * first at least kHeapGrowMin, each next one twice the previous. */
constexpr unsigned kHeapGrowRegions   = 7u;
constexpr uint32_t kHeapGrowMin       = 8u * 1024u;
constexpr unsigned kRxRingSize        = 64u;
constexpr uint32_t kPagedMapBytes
    = (CODE_ARENA_PAGES > 0) ? (CODE_ARENA_PAGES + 7u) / 8u : 1u;

struct proc_slot_t
{
  /* Its block of the SRAM pool (step 2): what the loader places (globals;
   * also the code without PSRAM), the heap, then the main stack at the top
   * (also a guest's task stack). Sized at exec from what the app needs
   * (UNIX_APP_NEEDS, or the defaults); freed when the slot is reaped. */
  uint8_t*       blk;
  uint32_t       blk_len;
  /* Its main stack, a block of its own (docs/dynamic_design.md 10.3: only
   * the biggest piece must be contiguous); null: the stack is the end of
   * blk (an app without PSRAM, whose code is in blk too). */
  uint8_t*       stack_blk;
  /* Where blk came from: the SRAM pool, or (ARM root, when the pool has no
   * gap for it) the PSRAM heap area. */
  struct blk_area_t* blk_area;
  uint8_t*       stack_lo; /* the main stack: [stack_lo, stack_lo + stack_sz) */
  uint32_t       stack_sz;
  /* The second thread's stack (thread_create): a pool block taken then,
   * of tstack_sz bytes, freed at thread_join or when the slot is reaped. */
  uint8_t*       tstack;
  uint32_t       tstack_sz;
  tlb_space_t    space;
  thread*        th[kMaxThreadsPerProc];
  char           name[FAT32_NAME_MAX]; /* the app file's name */
  uint32_t       pid;
  uint32_t       arg;         /* = &args, passed to app_entry */
  unix_args_t    args;        /* the command line: argv[0] = the file name */
  unsigned       slot_idx;
  uint8_t        tty_ch; /* 0 = headless (no terminal yet), 1..8 = dynamic PTY */
  bool           is_guest; /* true = guest-ISA app on Core 1 (not a µOS++ thread) */
  uint8_t        guest_task; /* allocated mailbox task index (decoupled from slot), or 0xFF */
  uint32_t       code_len;
  uint32_t       entry_off;   /* app_entry, from code_base */
  uint32_t       code_base;   /* where the app's code is: the PSRAM app area, or its pool block */
  uint8_t*       code_blk;    /* its block in the PSRAM app area (freed at exit), or null */
  /* Opt-in code-VMEM paged native app: code lives in an executable arena
   * span from s_code_vm; its page images are backed by code_blk (first
   * span_pages * 4 KB). code_owner and code_backing_token are released in
   * elf_release(). */
  bool           code_paged;
  uint16_t       code_owner;
  /* `code evict` from the shell: the request (0 none, 1 + span page, or
   * kCodeEvictLru) and its result, done by the app itself at a safe point
   * (code_evict_safe_point), never while it may execute its code. */
  volatile uint32_t code_evict_req;
  volatile int32_t  code_evict_rc;
  uint16_t       code_span_pages;   /* total reserved pages: main + overlay window */
  uint16_t       code_main_pages;   /* pages linked for the main ELF */
  uint16_t       code_overlay_pages; /* reserved trailing overlay-window pages */
  uint16_t       code_overlay_used;  /* pages in the currently loaded overlay (0: none) */
  uint16_t       code_rx_pages;
  uint32_t       code_backing_token;
  uint32_t       code_overlay_token;
  uint32_t       code_overlay_extent; /* active overlay store extent, or 0 */
  uint8_t        code_fixed_map[kPagedMapBytes]; /* 1 = fixed/resident page */
  /* A code-cache hit: the code runs from flash; its globals (and its
   * libraries') are in this fixed PSRAM app-area block, reserved for the
   * cache entry. */
  uint8_t*       globals_blk;
  uint32_t       globals_len;
  lib_hdr_t*     lib_hdr;     /* the libraries' header: the process's window, or globals_blk */
  int16_t        lib_win;     /* allocated PSRAM library window id, or -1 */
  bool           from_flash;
  uint32_t       flash_extent; /* app-store offset of its cache entry, or 0 */
  volatile bool  ready;
  volatile bool  done;
  uint32_t       t_run0, t_run1; /* sysclock ticks (ms): launched, done (bench) */
  volatile bool  stop_req;
  volatile int   exit_code;
  volatile bool  active;
  /* Per-process interactive keyboard input ring buffer (routed by tty_ch). */
  uint8_t        rx_buf[kRxRingSize];
  uint8_t        rx_head;
  uint8_t        rx_tail;
  /* Secondary worker thread spawned by the PIC app via sys->thread_create(). */
  upic_thread_fn worker_fn;
  uint32_t       worker_arg;
  volatile bool  worker_ready;
  volatile bool  worker_done;
  volatile int   worker_rc;
  volatile bool  worker_active;
  /* Per-CPU presence flags (separate bytes -> no RP2350 SRAM atomic race). */
  volatile uint8_t seen_cpu[2];
  /* sys->getcpu() answers per CPU: where the app's threads really ran. */
  volatile uint32_t getcpu_n[2];
  /* .ELF apps: constructors/destructors, the slot heap, atexit list. */
  bool           is_elf;
  uint32_t       init_base;   /* .init_array: address, number of entries */
  uint32_t       init_count;
  uint32_t       fini_base;   /* .fini_array */
  uint32_t       fini_count;
  /* Its libraries (.lib): their code follows the app's in code_blk;
   * their globals and their header (lib_hdr_t) are in the slot's PSRAM
   * library window (lib_hdr_of()). */
  uint32_t       lib_code_base; /* run address of their code, or 0 */
  /* Shared libraries in flash whose unwind tables it registered (their code). */
  uint32_t       ux[LIB_HDR_MAX];
  uint8_t        nux;
  uint8_t        nlibs;
  /* SMMU-aliased globally shared libraries of this process (FK_LIBSHARE):
   * refs to their global store entries; their fixed data VAs and metadata
   * are read from the entry header at launch. */
  struct proc_share_t
  {
    uint32_t extent, generation;
  } shares[LIB_HDR_MAX];
  uint8_t        nshares;
  uint8_t*       heap_lo;     /* [heap_lo, heap_hi): the process heap's first region, */
  uint8_t*       heap_hi;     /* in its pool block (between globals and main stack) */
  /* The regions the heap grew by (native ARM apps): blocks taken when a
   * malloc found no room, given back when they are entirely free again. */
  struct heap_rgn_t
  {
    uint8_t*                  lo;
    uint8_t*                  hi;
    struct blk_area_t*        area; /* where the block came from */
  }              xheap[kHeapGrowRegions];
  uint8_t        nxheap;
  /* Measured (memstat, docs/dynamic_design.md 10.5): the heap's bytes in
   * use (blocks with their headers) and their peak, native .ELF apps; the
   * most of its second thread's stack used. */
  uint32_t       heap_used;
  uint32_t       heap_peak;
  uint32_t       tstack_hw;
  /* __aeabi_atexit & co: a list (last registered first) whose nodes come
   * from the process's own heap: no limit, nothing in SRAM when unused. */
  struct atx_node
  {
    void (*fn) (void*);
    void*     arg;
    atx_node* next;
  }*             atx;
  /* C++ exceptions (step 2): libsupc++'s per-thread state (caught list,
   * uncaught count, propagating list: 12 B), one per thread of the app. */
  uint32_t       eh_globals[kMaxThreadsPerProc][3];
  /* RISC-V: the frame tables its modules registered (crtbegin.o's
   * constructor), dropped when it ends if their destructor did not: a
   * list whose nodes come from the process's heap (no limit). */
  struct eh_node
  {
    const void* begin;
    eh_node*    next;
  }*             eh;
  uint16_t       neh;
  /* Threads made through the µOS++ API (th[2..]): the stack the OS took
   * for each from the slot heap (null: the app gave one), and the order
   * they were made in. */
  void*          ustack[kMaxThreadsPerProc];
  uint32_t       useq[kMaxThreadsPerProc];
  uint32_t       useq_next;
  /* True while the OS makes a µOS++ object of its own in this process's
   * thread (its second thread): the memory then comes from the OS heap. */
  volatile bool  kalloc;
};

/* Process descriptors are allocated from the SRAM pool on admission and
 * freed on reap; this small pointer table is the interrupt-safe index.
 * s_procs[i] is null for a free slot. */
static proc_slot_t*     s_procs[kMaxProcSlots];
/* An always-idle dummy descriptor so loops over the table can test
 * ->active without a null check on every index; slot lookup/allocation
 * uses s_procs[] directly. */
static proc_slot_t      s_proc_dead;
static inline proc_slot_t*
proc_at (unsigned i)
{
  return (i < kMaxProcSlots && s_procs[i] != nullptr) ? s_procs[i] : &s_proc_dead;
}
static proc_slot_t* proc_desc_acquire (unsigned slot);
static void         proc_desc_release (unsigned slot);
static void memstat_fill (void* lo, uint32_t len);  /* memstat, below */
static void memstat_tstack (proc_slot_t* p);
struct app_needs_t;
static void memstat_size (const char* name, bool guest, app_needs_t& nd);
static uint32_t         s_next_pid          = 1u;
static thread*          g_shell_thread      = nullptr;
static thread*          g_guest_proxy_thread   = nullptr;
static uint8_t          s_guest_proxy_stack[4096] __attribute__ ((aligned (8)));
static volatile bool    g_core1_is_guest    = false;

/* No thread is ever pinned (µOS++ SMP style: every thread keeps AFF=0+1).
 * While Core 1 runs another ISA it is taken out of scheduling with
 * scheduler::cpu_online (1, false); Core 0 then runs every thread from the
 * shared ready list. Wake the other core only while it is online. */
static inline void
kick_other_cpu (void)
{
  unsigned other = 1u ^ (port_cpu_id () & 1u);
  if (os::rtos::scheduler::cpu_online (other))
    port_smp_ipi (other);
}
static unsigned         g_guest_active_count   = 0u;
static uint32_t         g_guest_switches = 0u;

/* Look up calling process slot by µOS++ thread pointer (CPU-independent!). */
static proc_slot_t*
current_proc (void)
{
  unsigned cpu = port_cpu_id ();
  thread*  cur = os::rtos::scheduler::current_thread_[cpu];
  if (!cur)
    return nullptr;
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active)
      for (unsigned t = 0u; t < kMaxThreadsPerProc; ++t)
        if (proc_at (i)->th[t] == cur)
          return proc_at (i);
  return nullptr;
}

/* The OS makes a µOS++ object of its own in an app's thread (a sys call):
 * its memory comes from the OS heap, not the app's (app_uos_resource). */
struct os_alloc_scope
{
  proc_slot_t* p;
  os_alloc_scope () : p (current_proc ())
  {
    if (p)
      p->kalloc = true;
  }
  ~os_alloc_scope ()
  {
    if (p)
      p->kalloc = false;
  }
};

/* -------------------------------------------------------------------------
 * .ELF apps (docs/cpp_apps_design.md, step 1: native apps on the ARM root)
 *
 * An .ELF app is an ET_REL object (g++ ... -r). exec reads it into the
 * PSRAM app area (or, without PSRAM, into the SRAM pool), SCL's scl::reloc
 * places its code there and its globals into the process's pool block, and
 * links its imports against g_app_exports[] (the C++ runtime the OS gives
 * apps). The process's own thread runs its constructors before app_entry
 * and its destructors after. The heap follows the globals in the block.
 * ------------------------------------------------------------------------- */

/* The C++ runtime of native .ELF apps (heap, new/delete, atexit, guards,
 * exceptions) and their export table: on both roots, for the root's own
 * apps (ARM guests on the RISC-V root use arm_sup's, RISC-V guests on the
 * ARM root rv_sup's). */
#define ELF_NATIVE_RT 1

#if ELF_NATIVE_RT
/* The slot heaps are guarded by the µOS++ kernel lock (SMP, nests): the
 * µOS++ allocator calls the app resource (app_uos_resource) inside it, so a
 * mutex cannot be used. Short sections: a heap walk (8 KB by default). */
/* Function-local statics of apps (__cxa_guard_*): held while their
 * constructor runs, so recursive. */
static mutex_recursive s_app_guard_mtx{ "app-guard" };

/* Slot heap: blocks of [8-byte header | payload], the header holds the
 * payload size (multiple of 8) and a used flag. First fit; free neighbours
 * merge while searching. */
struct app_blk_t
{
  uint32_t size;
  uint32_t used;
};

/* A free region [lo, hi) holding one free block. */
static void
app_rgn_init (uint8_t* lo, uint8_t* hi)
{
  app_blk_t* b = reinterpret_cast<app_blk_t*> (lo);
  b->size      = (static_cast<uint32_t> (hi - lo) - sizeof (app_blk_t)) & ~7u;
  b->used      = 0u;
}

static void
app_heap_init (proc_slot_t* p, uint8_t* lo, uint8_t* hi)
{
  lo = reinterpret_cast<uint8_t*> ((reinterpret_cast<uintptr_t> (lo) + 7u) & ~7u);
  p->heap_lo = lo;
  p->heap_hi = hi;
  p->nxheap  = 0u;
  if (hi > lo && static_cast<uint32_t> (hi - lo) >= 2u * sizeof (app_blk_t))
    app_rgn_init (lo, hi);
  else
    p->heap_hi = lo; /* no heap */
}

/* First fit in one region [lo, hi), merging the free blocks it walks. */
static void*
app_rgn_alloc (uint8_t* lo, uint8_t* hi, uint32_t want)
{
  uint8_t* at = lo;
  while (at + sizeof (app_blk_t) <= hi)
    {
      app_blk_t* b = reinterpret_cast<app_blk_t*> (at);
      if (!b->used)
        {
          /* Merge the free blocks that follow. */
          for (;;)
            {
              uint8_t* nx = at + sizeof (app_blk_t) + b->size;
              if (nx + sizeof (app_blk_t) > hi)
                break;
              app_blk_t* nb = reinterpret_cast<app_blk_t*> (nx);
              if (nb->used)
                break;
              b->size += sizeof (app_blk_t) + nb->size;
            }
          if (b->size >= want)
            {
              if (b->size >= want + 2u * sizeof (app_blk_t))
                {
                  app_blk_t* rest
                      = reinterpret_cast<app_blk_t*> (at + sizeof (app_blk_t) + want);
                  rest->size = b->size - want - sizeof (app_blk_t);
                  rest->used = 0u;
                  b->size    = want;
                }
              b->used = 1u;
              return at + sizeof (app_blk_t);
            }
        }
      at += sizeof (app_blk_t) + b->size;
    }
  return nullptr;
}

/* Where the heap grows from (defined with the pool, below): `len` bytes,
 * else at least `need`; the SRAM pool first, then the PSRAM heap area.
 * *got: the size taken; *area: where to give it back. Null: no room. */
static uint8_t* heap_grow_take (uint32_t len, uint32_t need, uint32_t* got, blk_area_t** area);
static uint32_t g_guest_heap_grows; /* regions given to guests' heaps (RV_RPC_HEAP_GROW) */
static void     heap_grow_give (blk_area_t* area, void* blk);
static bool     psram_heap_ok (void);

/* Called with the kernel lock held (app_malloc, the µOS++ resource). */
static void*
app_heap_alloc_raw (proc_slot_t* p, size_t n)
{
  if (n > (16u << 20)) /* more than any area */
    return nullptr;
  uint32_t want = (static_cast<uint32_t> (n) + 7u) & ~7u;
  if (want == 0u)
    want = 8u;
  if (void* q = app_rgn_alloc (p->heap_lo, p->heap_hi, want))
    return q;
  for (unsigned i = 0u; i < p->nxheap; ++i)
    if (void* q = app_rgn_alloc (p->xheap[i].lo, p->xheap[i].hi, want))
      return q;
  /* No room: grow by one more region, twice the previous one (at least
   * what this call needs), or just what it needs when that does not fit;
   * from the SRAM pool, else from PSRAM. */
  if (p->nxheap >= kHeapGrowRegions)
    return nullptr;
  const uint32_t need = want + 2u * sizeof (app_blk_t);
  uint32_t       len  = kHeapGrowMin << p->nxheap;
  if (len < need)
    len = need;
  blk_area_t* area = nullptr;
  uint8_t*    blk  = heap_grow_take (len, need, &len, &area);
  if (blk == nullptr)
    return nullptr;
  len = len & ~7u;
  app_rgn_init (blk, blk + len);
  p->xheap[p->nxheap++] = proc_slot_t::heap_rgn_t{ blk, blk + len, area };
  return app_rgn_alloc (blk, blk + len, want);
}

/* app_heap_alloc_raw, counted: the bytes in use and their peak. */
static void*
app_heap_alloc (proc_slot_t* p, size_t n)
{
  void* q = app_heap_alloc_raw (p, n);
  if (q != nullptr)
    {
      const app_blk_t* b = reinterpret_cast<const app_blk_t*> (static_cast<uint8_t*> (q)
                                                               - sizeof (app_blk_t));
      p->heap_used += b->size + sizeof (app_blk_t);
      if (p->heap_used > p->heap_peak)
        p->heap_peak = p->heap_used;
    }
  return q;
}

/* The region of the heap that holds ptr: 0 = the first, i + 1 = xheap[i];
 * -1 if none. */
static int
app_heap_rgn (const proc_slot_t* p, const void* ptr)
{
  const uint8_t* q = static_cast<const uint8_t*> (ptr);
  if (p->heap_lo != nullptr && q >= p->heap_lo && q < p->heap_hi)
    return 0;
  for (unsigned i = 0u; i < p->nxheap; ++i)
    if (q >= p->xheap[i].lo && q < p->xheap[i].hi)
      return static_cast<int> (i) + 1;
  return -1;
}

static app_blk_t*
app_heap_block (proc_slot_t* p, void* ptr)
{
  const int r = ptr ? app_heap_rgn (p, ptr) : -1;
  if (r < 0)
    return nullptr;
  uint8_t*       q  = static_cast<uint8_t*> (ptr);
  const uint8_t* lo = (r == 0) ? p->heap_lo : p->xheap[r - 1].lo;
  if (q < lo + sizeof (app_blk_t))
    return nullptr;
  return reinterpret_cast<app_blk_t*> (q - sizeof (app_blk_t));
}

/* Free ptr (an allocation of p's heap; nothing otherwise). A grown region
 * that is entirely free again goes back to where it came from, so the
 * memory serves other apps. Called with the kernel lock held. */
static void
app_heap_release (proc_slot_t* p, void* ptr)
{
  app_blk_t* b = app_heap_block (p, ptr);
  if (b == nullptr)
    return;
  const uint32_t nb = b->size + sizeof (app_blk_t);
  p->heap_used      = p->heap_used > nb ? p->heap_used - nb : 0u;
  b->used     = 0u;
  const int r = app_heap_rgn (p, ptr);
  if (r <= 0)
    return;
  proc_slot_t::heap_rgn_t& g = p->xheap[r - 1];
  /* Entirely free: the free blocks from its start reach its end. */
  uint8_t* at = g.lo;
  while (at + sizeof (app_blk_t) <= g.hi)
    {
      const app_blk_t* x = reinterpret_cast<const app_blk_t*> (at);
      if (x->used)
        return;
      at += sizeof (app_blk_t) + x->size;
    }
  heap_grow_give (g.area, g.lo);
  for (unsigned i = static_cast<unsigned> (r); i < p->nxheap; ++i)
    p->xheap[i - 1u] = p->xheap[i];
  p->nxheap--;
}

/* At the end of the process: every grown region back (the first region
 * is part of the process's block). */
static void
app_heap_drop (proc_slot_t* p)
{
  for (unsigned i = 0u; i < p->nxheap; ++i)
    heap_grow_give (p->xheap[i].area, p->xheap[i].lo);
  p->nxheap = 0u;
}

/* The process of the calling thread, if it is an .ELF app. */
static proc_slot_t*
app_self (void)
{
  proc_slot_t* p = current_proc ();
  return (p && p->is_elf && !p->is_guest) ? p : nullptr;
}

static void uos_proc_end (proc_slot_t* p);

/* A fatal error in an app (out of memory in new, pure virtual call): say
 * so and end the calling thread of the app, as if it returned -1. In the
 * main thread, the threads it made through the µOS++ API are ended first
 * (its destructors do not run); in one of those, the app is asked to stop
 * (stop_req) and the main thread ends it as usual. */
[[noreturn]] static void
app_fatal (const char* what)
{
  proc_slot_t* p = current_proc ();
  shprintf ("\n[%s] fatal: %s\n", p ? p->name : "?", what);
  if (p)
    {
      thread* cur = os::rtos::scheduler::current_thread_[port_cpu_id ()];
      if (cur == p->th[1])
        {
          p->worker_rc = -1;
          cpu_mb ();
          p->worker_done = true;
        }
      else if (cur == p->th[0])
        {
          uos_proc_end (p);
          p->exit_code = -1;
          p->t_run1    = static_cast<uint32_t> (sysclock.now ());
          cpu_mb ();
          p->done = true;
        }
      else
        {
          p->stop_req = true;
          cpu_mb ();
        }
    }
  for (;;)
    this_thread::exit (nullptr);
}

/* assert () and abort () in an app (µOS++'s inline header code asserts
 * too): end the app, not the OS (the kernel's own __assert_func halts). */
[[noreturn]] static void
app_assert_func (const char* file, int line, const char* func, const char* expr)
{
  char msg[160];
  std::snprintf (msg, sizeof msg, "assertion \"%s\" failed: %s:%d (%s)", expr ? expr : "?",
                 file ? file : "?", line, func ? func : "?");
  app_fatal (msg);
}

[[noreturn]] static void
app_abort (void)
{
  app_fatal ("abort ()");
}

static void elf_run_fini (proc_slot_t* p);
static void lib_run_fini (proc_slot_t* p);

/* exit (code) of libc-arm.lib (newlib's _exit): the process ends as when
 * main returns, its atexit functions and destructors run, then its
 * libraries'. From another of its threads: that thread ends, as on a
 * fatal error. */
[[noreturn]] static void
app_unix_exit (int code)
{
  proc_slot_t* p = current_proc ();
  if (p)
    {
      thread* cur = os::rtos::scheduler::current_thread_[port_cpu_id ()];
      if (cur == p->th[0])
        {
          elf_run_fini (p);
          lib_run_fini (p);
          uos_proc_end (p);
          p->exit_code = code;
          p->t_run1    = static_cast<uint32_t> (sysclock.now ());
          cpu_mb ();
          p->done = true;
        }
      else if (cur == p->th[1])
        {
          p->worker_rc = code;
          cpu_mb ();
          p->worker_done = true;
        }
      else
        {
          p->stop_req = true;
          cpu_mb ();
        }
    }
  for (;;)
    this_thread::exit (nullptr);
}

static void*
app_malloc (size_t n)
{
  proc_slot_t* p = app_self ();
  if (!p)
    return nullptr;
  scheduler::kernel_critical_section scs;
  return app_heap_alloc (p, n);
}

static void
app_free (void* ptr)
{
  proc_slot_t* p = app_self ();
  if (!p || !ptr)
    return;
  scheduler::kernel_critical_section scs;
  app_heap_release (p, ptr);
}

static void*
app_calloc (size_t n, size_t sz)
{
  if (sz && n > static_cast<size_t> (-1) / sz)
    return nullptr;
  void* q = app_malloc (n * sz);
  if (q)
    std::memset (q, 0, n * sz);
  return q;
}

static void*
app_realloc (void* old, size_t n)
{
  if (!old)
    return app_malloc (n);
  if (n == 0u)
    {
      app_free (old);
      return nullptr;
    }
  proc_slot_t* p = app_self ();
  if (!p)
    return nullptr;
  app_blk_t* b = app_heap_block (p, old);
  if (!b)
    return nullptr;
  if (b->size >= n)
    return old;
  void* q = app_malloc (n);
  if (q)
    {
      std::memcpy (q, old, b->size);
      app_free (old);
    }
  return q;
}

/* operator new must not return null without exceptions: out of memory ends
 * the thread (app_fatal). The nothrow forms return null. */
static void*
app_new (size_t n)
{
  void* q = app_malloc (n);
  if (!q)
    app_fatal (psram_heap_ok ()
                   ? "out of memory in operator new (the heap cannot grow: the SRAM pool and the PSRAM heap area are full)"
                   : "out of memory in operator new (the heap cannot grow: the SRAM pool is full)");
  return q;
}
static void*
app_new_nothrow (size_t n, const void*)
{
  return app_malloc (n);
}
static void
app_delete (void* ptr)
{
  app_free (ptr);
}
static void
app_delete_sized (void* ptr, size_t)
{
  app_free (ptr);
}
static void
app_pure_virtual (void)
{
  app_fatal ("pure virtual function called");
}

/* Destructors of global objects: GCC registers them with __aeabi_atexit
 * (ARM EABI), __cxa_atexit or atexit (-fno-use-cxa-atexit). They run in
 * reverse order when app_entry returns. */
static int
app_atexit_push (proc_slot_t* p, void (*fn) (void*), void* arg)
{
  if (!p)
    return -1;
  scheduler::kernel_critical_section scs;
  auto* n = static_cast<proc_slot_t::atx_node*> (app_heap_alloc (p, sizeof (proc_slot_t::atx_node)));
  if (!n)
    return -1; /* its heap is full */
  n->fn   = fn;
  n->arg  = arg;
  n->next = p->atx;
  p->atx  = n;
  return 0;
}

static int
app_atexit_add (void (*fn) (void*), void* arg)
{
  return app_atexit_push (app_self (), fn, arg);
}
static int
app_aeabi_atexit (void* arg, void (*fn) (void*), void*)
{
  return app_atexit_add (fn, arg);
}
static int
app_cxa_atexit (void (*fn) (void*), void* arg, void*)
{
  return app_atexit_add (fn, arg);
}
static int
app_atexit (void (*fn) (void))
{
  return app_atexit_add (reinterpret_cast<void (*) (void*)> (fn), nullptr);
}
static uint32_t s_app_dso_handle; /* __dso_handle: only its address is used */

/* Function-local statics (apps built without -fno-threadsafe-statics). */
static int
app_guard_acquire (uint32_t* g)
{
  s_app_guard_mtx.lock ();
  if (*g & 1u)
    {
      s_app_guard_mtx.unlock ();
      return 0;
    }
  return 1; /* the caller constructs, then release (or abort) */
}
static void
app_guard_release (uint32_t* g)
{
  *g = 1u;
  s_app_guard_mtx.unlock ();
}
static void
app_guard_abort (uint32_t*)
{
  s_app_guard_mtx.unlock ();
}

/* C++ exceptions (step 2). The OS links the full libsupc++ (the newlib
 * nano one has no unwind tables: a throw could not leave __cxa_throw) and
 * replaces three of its parts, so that apps on two cores do not share
 * state and do not use the OS heap:
 *   - __cxa_get_globals(_fast): one state per app thread (libsupc++ has a
 *     single static one, as newlib has no threads);
 *   - __cxa_allocate_exception / __cxa_free_exception: exception objects
 *     on the app's slot heap (libsupc++ uses the OS malloc);
 *   - the terminate handler: an uncaught exception ends the app thread
 *     (fatal), not the OS (libsupc++'s default prints and aborts). */
#include <unwind.h>

#if defined(__arm__)
/* The header libsupc++ puts before each exception object: the C++ ABI's
 * __cxa_refcounted_exception for ARM EHABI. Derived from the ABI layout
 * and checked: 128 B, as in this toolchain's eh_alloc.o (add r0, #128). */
struct app_cxa_header_t
{
  int                   reference_count;
  void*                 type;
  void*                 destructor;
  void*                 unexpected_handler;
  void*                 terminate_handler;
  void*                 next_exception;
  int                   handler_count;
  void*                 next_propagating;
  int                   propagation_count;
  _Unwind_Control_Block unwind_header;
};
static_assert (sizeof (app_cxa_header_t) == 128u,
               "C++ exception header: the ABI layout changed");
#else
/* RISC-V (the generic Itanium ABI, _Unwind_Exception 16-byte aligned):
 * 96 B, as in this toolchain's eh_alloc.o (addi a0, a0, 96). */
struct app_cxa_header_t
{
  alignas (16) unsigned char b[96];
};
static_assert (sizeof (app_cxa_header_t) == 96u,
               "C++ exception header: the ABI layout changed");
#endif

static uint32_t s_os_eh_globals[3]; /* a thread that is not an app's */

extern "C" void*
__cxa_get_globals_fast (void)
{
  unsigned cpu = port_cpu_id ();
  thread*  cur = os::rtos::scheduler::current_thread_[cpu];
  if (cur)
    for (unsigned i = 0u; i < kMaxProcSlots; ++i)
      if (proc_at (i)->active)
        for (unsigned t = 0u; t < kMaxThreadsPerProc; ++t)
          if (proc_at (i)->th[t] == cur)
            return proc_at (i)->eh_globals[t];
  return s_os_eh_globals;
}
extern "C" void*
__cxa_get_globals (void)
{
  return __cxa_get_globals_fast ();
}

extern "C" void*
__cxa_allocate_exception (size_t thrown_size)
{
  void* h = app_malloc (sizeof (app_cxa_header_t) + thrown_size);
  if (!h)
    app_fatal ("out of memory for a C++ exception");
  std::memset (h, 0, sizeof (app_cxa_header_t));
  return static_cast<uint8_t*> (h) + sizeof (app_cxa_header_t);
}
extern "C" void
__cxa_free_exception (void* obj)
{
  app_free (static_cast<uint8_t*> (obj) - sizeof (app_cxa_header_t));
}

[[noreturn]] static void
app_terminate (void)
{
  app_fatal ("uncaught C++ exception (std::terminate)");
}
/* libsupc++'s handler variable (eh_term_handler.o, not linked then: its
 * default, the verbose handler, would pull in the demangler). */
namespace __cxxabiv1
{
  void (*__terminate_handler) () = app_terminate;
}

#if !defined(__arm__)
/* RISC-V: the frame tables (.eh_frame) of the kernel and of each app and
 * library module, in libgcc's list. A module registers its own from
 * crtbegin.o's constructor (frame_dummy) and drops it from its destructor;
 * these wrappers keep the process's list too, so the tables of an app
 * that ends without its destructors (killed, uncaught exception) are
 * dropped before its memory is reused. One lock for the list: the two
 * cores look up frames in it (_Unwind_Find_FDE, wrapped at link time). */
extern "C" void  __register_frame_info (const void* begin, void* ob);
extern "C" void* __deregister_frame_info (const void* begin);
struct dwarf_eh_bases;
extern "C" const void* __real__Unwind_Find_FDE (void* pc, dwarf_eh_bases* bases);
static mutex_recursive s_eh_mtx{ "eh-frames" };

extern "C" const void*
__wrap__Unwind_Find_FDE (void* pc, dwarf_eh_bases* bases)
{
  s_eh_mtx.lock ();
  const void* f = __real__Unwind_Find_FDE (pc, bases);
  s_eh_mtx.unlock ();
  return f;
}

static void
app_register_frame_info (const void* begin, void* ob)
{
  proc_slot_t*           p = app_self ();
  proc_slot_t::eh_node* n = nullptr;
  if (p)
    {
      scheduler::kernel_critical_section scs;
      n = static_cast<proc_slot_t::eh_node*> (app_heap_alloc (p, sizeof (proc_slot_t::eh_node)));
    }
  s_eh_mtx.lock ();
  if (n)
    {
      n->begin = begin;
      n->next  = p->eh;
      p->eh    = n;
      p->neh++;
      __register_frame_info (begin, ob);
    }
  else if (p)
    shprintf ("[%s] its heap is full: frames of %p not registered\n", p->name, begin);
  s_eh_mtx.unlock ();
}

static void*
app_deregister_frame_info (const void* begin)
{
  proc_slot_t*           p    = app_self ();
  void*                  ob   = nullptr;
  proc_slot_t::eh_node*  gone = nullptr;
  s_eh_mtx.lock ();
  for (proc_slot_t::eh_node** pp = p ? &p->eh : nullptr; pp && *pp; pp = &(*pp)->next)
    if ((*pp)->begin == begin)
      {
        ob   = __deregister_frame_info (begin);
        gone = *pp;
        *pp  = gone->next;
        p->neh--;
        break;
      }
  s_eh_mtx.unlock ();
  if (gone)
    {
      scheduler::kernel_critical_section scs;
      app_heap_release (p, gone);
    }
  return ob;
}

/* The end of a process: the tables still registered. */
static void
app_eh_frames_drop (proc_slot_t* p)
{
  s_eh_mtx.lock ();
  for (proc_slot_t::eh_node* n = p->eh; n != nullptr; n = n->next)
    (void)__deregister_frame_info (n->begin); /* the nodes go with the heap */
  p->eh  = nullptr;
  p->neh = 0u;
  s_eh_mtx.unlock ();
}

/* The kernel's own tables (unix_rv.ld): libsupc++'s and the unwinder's. */
extern "C" const char __eh_frame_start[];
static void
os_eh_frames_init (void)
{
  static uint32_t ob[8]; /* libgcc's struct object (24 B) */
  __register_frame_info (__eh_frame_start, ob);
}
#else
static void
app_eh_frames_drop (proc_slot_t*)
{
}
#endif

#if defined(__arm__)
extern "C"
{
  /* newlib's ARM EABI memory helpers (GCC may call them by itself). */
  void __aeabi_memcpy (void*, const void*, size_t);
  void __aeabi_memcpy4 (void*, const void*, size_t);
  void __aeabi_memcpy8 (void*, const void*, size_t);
  void __aeabi_memmove (void*, const void*, size_t);
  void __aeabi_memmove4 (void*, const void*, size_t);
  void __aeabi_memmove8 (void*, const void*, size_t);
  void __aeabi_memset (void*, size_t, int);
  void __aeabi_memset4 (void*, size_t, int);
  void __aeabi_memset8 (void*, size_t, int);
  void __aeabi_memclr (void*, size_t);
  void __aeabi_memclr4 (void*, size_t);
  void __aeabi_memclr8 (void*, size_t);
}
#endif

/* C++ exceptions and RTTI for .ELF apps (step 2): the OS links libsupc++'s
 * runtime and the ARM EHABI unwinder once; apps import them by name. Each
 * name is declared here as an external object with that linker name
 * (asm label), so the linker pulls it from libsupc++/libgcc; only its
 * address is used. */
#if defined(__arm__)
#define APP_RT_ISA_THROW(X) X (__cxa_end_cleanup)
#define APP_RT_ISA_PR(X)                                                      \
  X (__aeabi_unwind_cpp_pr0) X (__aeabi_unwind_cpp_pr1) X (__aeabi_unwind_cpp_pr2)
#else
#define APP_RT_ISA_THROW(X)
#define APP_RT_ISA_PR(X)
#endif
/* type_info::operator== is out of line in ARM's libsupc++, inline in
 * RISC-V's (merged type names). */
#if defined(__arm__)
#define APP_RT_ISA_RTTI(X) X (_ZNKSt9type_infoeqERKS_)
#else
#define APP_RT_ISA_RTTI(X)
#endif
#define APP_RT_SYMBOLS(X)                                                     \
  /* throwing and catching */                                               \
  X (__cxa_allocate_exception) X (__cxa_free_exception) X (__cxa_throw)     \
  X (__cxa_rethrow) X (__cxa_begin_catch) X (__cxa_end_catch)               \
  APP_RT_ISA_THROW (X) X (__cxa_get_exception_ptr)                           \
  X (__cxa_current_exception_type) X (__cxa_call_unexpected)                \
  X (__cxa_bad_cast) X (__cxa_bad_typeid) X (_ZSt9terminatev)               \
  /* personality routines and the unwinder */                               \
  X (__gxx_personality_v0) APP_RT_ISA_PR (X) X (_Unwind_Resume)             \
  /* RTTI: dynamic_cast, type_info, the type-info class vtables */          \
  X (__dynamic_cast) APP_RT_ISA_RTTI (X)                                    \
  X (_ZTVN10__cxxabiv117__class_type_infoE)                                 \
  X (_ZTVN10__cxxabiv120__si_class_type_infoE)                              \
  X (_ZTVN10__cxxabiv121__vmi_class_type_infoE)                             \
  X (_ZTVN10__cxxabiv119__pointer_type_infoE)                               \
  /* type_info of the fundamental types (catch (int), ...) */               \
  X (_ZTIa) X (_ZTIb) X (_ZTIc) X (_ZTIh) X (_ZTIs) X (_ZTIt) X (_ZTIi)     \
  X (_ZTIj) X (_ZTIl) X (_ZTIm) X (_ZTIx) X (_ZTIy) X (_ZTIf) X (_ZTId)     \
  X (_ZTIPKc) X (_ZTIPc) X (_ZTIPKv) X (_ZTIPv)                             \
  /* std::exception, std::bad_alloc, std::bad_cast, std::bad_typeid */      \
  X (_ZTISt9exception) X (_ZTVSt9exception) X (_ZNKSt9exception4whatEv)     \
  X (_ZNSt9exceptionD0Ev) X (_ZNSt9exceptionD1Ev) X (_ZNSt9exceptionD2Ev)   \
  X (_ZTISt9bad_alloc) X (_ZTVSt9bad_alloc) X (_ZNKSt9bad_alloc4whatEv)     \
  X (_ZNSt9bad_allocD0Ev) X (_ZNSt9bad_allocD1Ev) X (_ZNSt9bad_allocD2Ev)   \
  X (_ZTISt8bad_cast) X (_ZTISt10bad_typeid)
#define APP_RT_DECL(s) extern "C" const char app_rt_##s __asm__ (#s);
APP_RT_SYMBOLS (APP_RT_DECL)
#undef APP_RT_DECL

/* What .ELF apps can import, by name (their undefined symbols). The OS API
 * itself stays the sys table passed to app_entry. */
struct app_export_t
{
  const char* name;
  uintptr_t   addr;
};
#define APP_EXPORT(n, f) { n, reinterpret_cast<uintptr_t> (f) }
static const app_export_t g_app_exports[] = {
  /* C++ allocation, on the slot heap (Itanium names for 32-bit size_t). */
  APP_EXPORT ("_Znwj", app_new),                       /* new */
  APP_EXPORT ("_Znaj", app_new),                       /* new[] */
  APP_EXPORT ("_ZnwjRKSt9nothrow_t", app_new_nothrow), /* new (nothrow) */
  APP_EXPORT ("_ZnajRKSt9nothrow_t", app_new_nothrow), /* new[] (nothrow) */
  APP_EXPORT ("_ZdlPv", app_delete),                   /* delete */
  APP_EXPORT ("_ZdaPv", app_delete),                   /* delete[] */
  APP_EXPORT ("_ZdlPvj", app_delete_sized),            /* sized delete */
  APP_EXPORT ("_ZdaPvj", app_delete_sized),            /* sized delete[] */
  APP_EXPORT ("_ZSt7nothrow", &std::nothrow),          /* std::nothrow */
  APP_EXPORT ("_ZdlPvRKSt9nothrow_t", app_delete_sized),
  APP_EXPORT ("_ZdaPvRKSt9nothrow_t", app_delete_sized),
  /* C allocation, on the same heap. */
  APP_EXPORT ("malloc", app_malloc),
  APP_EXPORT ("free", app_free),
  APP_EXPORT ("__assert_func", app_assert_func),
  APP_EXPORT ("abort", app_abort),
  APP_EXPORT ("__unix_exit", app_unix_exit), /* libc-arm.lib's _exit */
  APP_EXPORT ("calloc", app_calloc),
  APP_EXPORT ("realloc", app_realloc),
  /* C++ ABI. */
  APP_EXPORT ("__cxa_pure_virtual", app_pure_virtual),
  APP_EXPORT ("__cxa_deleted_virtual", app_pure_virtual),
  APP_EXPORT ("__aeabi_atexit", app_aeabi_atexit),
  APP_EXPORT ("__cxa_atexit", app_cxa_atexit),
  APP_EXPORT ("atexit", app_atexit),
  APP_EXPORT ("__dso_handle", &s_app_dso_handle),
  APP_EXPORT ("__cxa_guard_acquire", app_guard_acquire),
  APP_EXPORT ("__cxa_guard_release", app_guard_release),
  APP_EXPORT ("__cxa_guard_abort", app_guard_abort),
  /* Memory and string helpers (GCC emits memset/memcpy by itself). */
  APP_EXPORT ("memcpy", static_cast<void* (*) (void*, const void*, size_t)> (std::memcpy)),
  APP_EXPORT ("memmove", static_cast<void* (*) (void*, const void*, size_t)> (std::memmove)),
  APP_EXPORT ("memset", static_cast<void* (*) (void*, int, size_t)> (std::memset)),
  APP_EXPORT ("memcmp", static_cast<int (*) (const void*, const void*, size_t)> (std::memcmp)),
  APP_EXPORT ("strlen", static_cast<size_t (*) (const char*)> (std::strlen)),
  APP_EXPORT ("strcmp", static_cast<int (*) (const char*, const char*)> (std::strcmp)),
#if defined(__arm__)
  APP_EXPORT ("__aeabi_memcpy", __aeabi_memcpy),
  APP_EXPORT ("__aeabi_memcpy4", __aeabi_memcpy4),
  APP_EXPORT ("__aeabi_memcpy8", __aeabi_memcpy8),
  APP_EXPORT ("__aeabi_memmove", __aeabi_memmove),
  APP_EXPORT ("__aeabi_memmove4", __aeabi_memmove4),
  APP_EXPORT ("__aeabi_memmove8", __aeabi_memmove8),
  APP_EXPORT ("__aeabi_memset", __aeabi_memset),
  APP_EXPORT ("__aeabi_memset4", __aeabi_memset4),
  APP_EXPORT ("__aeabi_memset8", __aeabi_memset8),
  APP_EXPORT ("__aeabi_memclr", __aeabi_memclr),
  APP_EXPORT ("__aeabi_memclr4", __aeabi_memclr4),
  APP_EXPORT ("__aeabi_memclr8", __aeabi_memclr8),
#else
  /* The frame tables of each module (crtbegin.o's constructor). */
  APP_EXPORT ("__register_frame_info", app_register_frame_info),
  APP_EXPORT ("__deregister_frame_info", app_deregister_frame_info),
#endif
  /* Exceptions and RTTI (APP_RT_SYMBOLS above). */
#define APP_RT_ROW(s) APP_EXPORT (#s, &app_rt_##s),
  APP_RT_SYMBOLS (APP_RT_ROW)
#undef APP_RT_ROW
};
#undef APP_EXPORT

/* The µOS++ API (every global symbol of its rtos, libcpp, memory and utils
 * objects), sorted by name: generated at build time from the kernel's
 * objects (cmake/gen-uos-exports.py, gen/uos_exports.S). */
struct uos_export_t
{
  const char* name;
  uint32_t    addr;
};
extern "C" const uos_export_t g_uos_exports[];
extern "C" const uint32_t     g_uos_exports_count;

static const uos_export_t*
uos_export_find (std::string_view name)
{
  uint32_t lo = 0u, hi = g_uos_exports_count;
  while (lo < hi)
    {
      const uint32_t mid = lo + (hi - lo) / 2u;
      const int      c   = name.compare (g_uos_exports[mid].name);
      if (c == 0)
        return &g_uos_exports[mid];
      if (c < 0)
        hi = mid;
      else
        lo = mid + 1u;
    }
  return nullptr;
}

/* -------------------------------------------------------------------------
 * The µOS++ API of native apps: what the OS adds to the plain table
 * (docs/psram_flash_apps_design.md, "The µOS++ API for apps").
 *
 *   - Memory: s_app_uos_res replaces µOS++'s default memory resource.
 *     Called in an app's thread, it allocates from that app's slot heap
 *     (new of µOS++ objects, os_*_new, queue and pool storage); else from
 *     the OS heap, as before. A block is freed where its address is. So
 *     what an app allocates goes away with its slot.
 *   - Threads: the constructors are wrapped (by name, when the app is
 *     linked). The new thread enters the process (th[2..]) and is bound
 *     to its TLB space before it can run: sys calls, VRAM and the C++
 *     runtime see it as the app's. Its stack, if the app gives none, comes
 *     from the slot heap. Built as app_thread: a delete through the vtable
 *     also takes it out of the process.
 *   - The end of the app (its main thread, after its destructors): the
 *     threads it left are killed, newest first, and the clock-list entries
 *     in its memory (running timers) are unlinked.
 *   - An app cannot replace the OS's memory resources (set_*_resource).
 * ------------------------------------------------------------------------- */

class app_uos_resource : public os::rtos::memory::memory_resource
{
public:
  app_uos_resource () : memory_resource{ "app-uos" }
  {
  }
  os::rtos::memory::memory_resource* os_res = nullptr; /* the OS heap */

protected:
  void*
  do_allocate (std::size_t bytes, std::size_t alignment) override
  {
    proc_slot_t* p = app_self ();
    if (p && !p->kalloc && alignment <= 8u)
      {
        scheduler::kernel_critical_section scs;
        if (void* q = app_heap_alloc (p, bytes))
          return q;
      }
    /* Not an app, or its heap is full: the OS heap (in the second case
     * lost if the app ends without destroying the object). */
    return os_res->allocate (bytes, alignment);
  }

  void
  do_deallocate (void* addr, std::size_t bytes, std::size_t alignment) noexcept override
  {
    for (unsigned i = 0u; i < kMaxProcSlots; ++i)
      {
        proc_slot_t* q = proc_at (i);
        scheduler::kernel_critical_section scs;
        if (q->active && app_heap_rgn (q, addr) >= 0)
          {
            app_heap_release (q, addr);
            return;
          }
      }
    os_res->deallocate (addr, bytes, alignment);
  }
};
static app_uos_resource s_app_uos_res;

/* A thread an app makes with a constructor or os_thread_new / construct:
 * a thread (no member added) whose destructor takes it out of the
 * process; a delete through the vtable gets here too. */
class app_thread : public thread
{
public:
  app_thread (const char* name, func_t f, func_args_t a, const attributes& at)
      : thread{ name, f, a, at }
  {
  }
  app_thread (func_t f, func_args_t a, const attributes& at) : thread{ f, a, at }
  {
  }
  ~app_thread () override;
};
static_assert (sizeof (app_thread) == sizeof (thread), "app_thread adds no member");

/* thread::internal_construct_ is protected: reached through a derived
 * class (thread templates, e.g. thread_inclusive, call it). */
struct thread_access : thread
{
  static void
  construct (thread* t, func_t f, func_args_t a, const attributes& at, void* stack,
             std::size_t bytes)
  {
    (t->*(&thread_access::internal_construct_)) (f, a, at, stack, bytes);
  }
};

/* Enter thread object t (not built yet) in the calling app's process and
 * bind it to the app's TLB space. stack: taken from the slot heap, or null. */
static void
uos_thread_enter (void* t, void* stack)
{
  proc_slot_t* p = app_self ();
  if (!p)
    app_fatal ("a µOS++ thread made outside an app's thread");
  unsigned i = 2u;
  {
    scheduler::kernel_critical_section scs;
    while (i < kMaxThreadsPerProc && p->th[i])
      ++i;
    if (i < kMaxThreadsPerProc)
      {
        p->th[i]     = static_cast<thread*> (t);
        p->ustack[i] = stack;
        p->useq[i]   = ++p->useq_next;
        std::memset (p->eh_globals[i], 0, sizeof p->eh_globals[i]);
      }
  }
  if (i == kMaxThreadsPerProc)
    {
      app_free (stack);
      app_fatal ("too many µOS++ threads (os_config.json: uos_threads_per_proc)");
    }
  if (tlb_uos_bind_thread (t, &p->space) != TLB_OK)
    {
      p->th[i] = nullptr;
      app_free (stack);
      app_fatal ("no free TLB thread bind");
    }
}

/* Thread t leaves its process: killed if alive (kill waits until it is
 * gone; a thread cannot kill itself, so not when t is the caller), unbound,
 * its stack back to the slot heap. Nothing if t is not an app's thread. */
static void
uos_thread_leave (thread* t)
{
  for (unsigned k = 0u; k < kMaxProcSlots; ++k)
    {
      proc_slot_t* q = proc_at (k);
      if (!q->active)
        continue;
      for (unsigned i = 2u; i < kMaxThreadsPerProc; ++i)
        if (q->th[i] == t)
          {
            if (t == &this_thread::thread ())
              return;
            t->kill ();
            tlb_uos_unbind_thread (t);
            scheduler::kernel_critical_section scs;
            app_heap_release (q, q->ustack[i]);
            q->ustack[i] = nullptr;
            q->th[i]     = nullptr;
            return;
          }
    }
}

app_thread::~app_thread ()
{
  uos_thread_leave (this); /* then ~thread: already gone */
}

/* The attributes with a stack: the app's, or one from the slot heap
 * (returned; the size asked for, or µOS++'s default). */
static void*
uos_stack_for (thread::attributes& a)
{
  if (a.th_stack_address != nullptr && a.th_stack_size_bytes > thread::stack::min_size ())
    return nullptr;
  std::size_t n = a.th_stack_size_bytes > thread::stack::min_size () ? a.th_stack_size_bytes
                                                                     : thread::stack::default_size ();
  n       = (n + 7u) & ~static_cast<std::size_t> (7u);
  void* s = app_malloc (n);
  if (!s)
    app_fatal (psram_heap_ok ()
                   ? "out of memory for a thread stack (the heap cannot grow: the SRAM pool and the PSRAM heap area are full)"
                   : "out of memory for a thread stack (the heap cannot grow: the SRAM pool is full)");
  a.th_stack_address    = s;
  a.th_stack_size_bytes = n;
  return s;
}

static void*
uos_thread_build (void* self, const char* name, bool named, thread::func_t f,
                  thread::func_args_t a, const thread::attributes& attr)
{
  thread::attributes at = attr;
  uos_thread_enter (self, uos_stack_for (at));
  if (named)
    new (self) app_thread (name, f, a, at);
  else
    new (self) app_thread (f, a, at);
  return self; /* ARM C++ ABI: a constructor returns this */
}

/* thread::thread (name, func, args, attr, allocator), C1 and C2. */
static void*
w_thread_ctor_named (void* self, const char* name, thread::func_t f, thread::func_args_t a,
                     const thread::attributes& attr, const void*)
{
  return uos_thread_build (self, name, true, f, a, attr);
}

/* thread::thread (func, args, attr, allocator), C1 and C2. */
static void*
w_thread_ctor (void* self, thread::func_t f, thread::func_args_t a,
               const thread::attributes& attr, const void*)
{
  return uos_thread_build (self, nullptr, false, f, a, attr);
}

/* thread::internal_construct_: thread templates, their stack given. */
static void
w_thread_internal_construct (thread* self, thread::func_t f, thread::func_args_t a,
                             const thread::attributes& attr, void* stack, std::size_t bytes)
{
  uos_thread_enter (self, nullptr);
  thread_access::construct (self, f, a, attr, stack, bytes);
}

/* thread::~thread: D1 and D2 (return this), D0 (and delete). */
static void*
w_thread_dtor (thread* self)
{
  uos_thread_leave (self);
  self->thread::~thread ();
  return self;
}
static void
w_thread_dtor_delete (thread* self)
{
  uos_thread_leave (self);
  self->thread::~thread ();
  thread::operator delete (self, sizeof (thread));
}

/* The C API: os_thread_construct (th, name, func, args, attr), and
 * os_thread_new (name, func, args, attr), its object from the slot heap.
 * os_thread_destruct / os_thread_delete reach ~app_thread by the vtable. */
static void
w_os_thread_construct (void* th, const char* name, thread::func_t f, thread::func_args_t a,
                       const thread::attributes* attr)
{
  uos_thread_build (th, name, true, f, a, attr ? *attr : thread::initializer);
}
static void*
w_os_thread_new (const char* name, thread::func_t f, thread::func_args_t a,
                 const thread::attributes* attr)
{
  void* mem = thread::operator new (sizeof (thread));
  return uos_thread_build (mem, name, true, f, a, attr ? *attr : thread::initializer);
}

/* set_default_resource, set_resource_typed<T>: the OS keeps its own; the
 * answer is the one in use. */
static os::rtos::memory::memory_resource*
w_set_rtos_resource (os::rtos::memory::memory_resource*)
{
  return os::rtos::memory::get_default_resource ();
}
static os::rtos::memory::memory_resource*
w_set_estd_resource (os::rtos::memory::memory_resource*)
{
  return os::estd::pmr::get_default_resource ();
}

struct uos_wrap_t
{
  const char* name;
  const void* fn;
};
#define UOS_ALLOC "RKNS0_6memory36allocator_stateless_default_resourceIyEE"
#define UOS_SETRT(T) "_ZN2os4rtos6memory18set_resource_typedI" T "EEPNS1_15memory_resourceES5_"
static const uos_wrap_t g_uos_wraps[] = {
  { "_ZN2os4rtos6threadC1EPKcPFPvS4_ES4_RKNS1_10attributesE" UOS_ALLOC, (const void*)&w_thread_ctor_named },
  { "_ZN2os4rtos6threadC2EPKcPFPvS4_ES4_RKNS1_10attributesE" UOS_ALLOC, (const void*)&w_thread_ctor_named },
  { "_ZN2os4rtos6threadC1EPFPvS2_ES2_RKNS1_10attributesE" UOS_ALLOC, (const void*)&w_thread_ctor },
  { "_ZN2os4rtos6threadC2EPFPvS2_ES2_RKNS1_10attributesE" UOS_ALLOC, (const void*)&w_thread_ctor },
  { "_ZN2os4rtos6thread19internal_construct_EPFPvS2_ES2_RKNS1_10attributesES2_j",
    (const void*)&w_thread_internal_construct },
  { "_ZN2os4rtos6threadD0Ev", (const void*)&w_thread_dtor_delete },
  { "_ZN2os4rtos6threadD1Ev", (const void*)&w_thread_dtor },
  { "_ZN2os4rtos6threadD2Ev", (const void*)&w_thread_dtor },
  { "os_thread_construct", (const void*)&w_os_thread_construct },
  { "os_thread_new", (const void*)&w_os_thread_new },
  { "_ZN2os4rtos6memory20set_default_resourceEPNS1_15memory_resourceE", (const void*)&w_set_rtos_resource },
  { UOS_SETRT ("NS0_6threadE"), (const void*)&w_set_rtos_resource },
  { UOS_SETRT ("NS0_18condition_variableE"), (const void*)&w_set_rtos_resource },
  { UOS_SETRT ("NS0_11event_flagsE"), (const void*)&w_set_rtos_resource },
  { UOS_SETRT ("NS0_11memory_poolE"), (const void*)&w_set_rtos_resource },
  { UOS_SETRT ("NS0_13message_queueE"), (const void*)&w_set_rtos_resource },
  { UOS_SETRT ("NS0_5mutexE"), (const void*)&w_set_rtos_resource },
  { UOS_SETRT ("NS0_9semaphoreE"), (const void*)&w_set_rtos_resource },
  { UOS_SETRT ("NS0_5timerE"), (const void*)&w_set_rtos_resource },
  { "_ZN2os4estd3pmr20set_default_resourceEPNS_4rtos6memory15memory_resourceE",
    (const void*)&w_set_estd_resource },
};
#undef UOS_ALLOC
#undef UOS_SETRT

/* At boot: the app resource in place, and every wrapped name still in the
 * µOS++ table (a µOS++ update that renames one is reported here). */
static void
uos_api_init (void)
{
  s_app_uos_res.os_res = os::rtos::memory::get_default_resource ();
  os::rtos::memory::set_default_resource (&s_app_uos_res);
  for (const uos_wrap_t& w : g_uos_wraps)
    if (!uos_export_find (w.name))
      shprintf ("  !! µOS++ API: wrapped symbol not in the table: %s\n", w.name);
}

/* Unlink the entries of a clock list that lie in [lo, hi). */
static void
uos_clock_sweep (os::rtos::internal::clock_timestamps_list& l, const uint8_t* lo,
                 const uint8_t* hi)
{
  interrupts::critical_section ics;
  if (l.empty ())
    return;
  os::utils::static_double_list_links* n
      = const_cast<os::rtos::internal::timestamp_node*> (l.head ());
  os::utils::static_double_list_links* last
      = const_cast<os::utils::static_double_list_links*> (l.tail ());
  for (;;)
    {
      auto*      nx  = n->next ();
      const bool end = (n == last);
      const auto* b  = reinterpret_cast<const uint8_t*> (n);
      if (b >= lo && b < hi)
        n->unlink ();
      if (end)
        break;
      n = nx;
    }
}

/* The end of a native app, in its main thread after its destructors: kill
 * the µOS++ threads it left, newest first (a thread's children are newer
 * than it), and unlink the clock entries in its globals and heap (its
 * running timers; the stacks of its main and second threads are not
 * swept). */
static void
uos_proc_end (proc_slot_t* p)
{
  for (;;)
    {
      unsigned last = 0u;
      for (unsigned i = 2u; i < kMaxThreadsPerProc; ++i)
        if (p->th[i] && (last == 0u || p->useq[i] > p->useq[last]))
          last = i;
      if (last == 0u)
        break;
      const char* n = p->th[last]->name ();
      shprintf ("[%s] thread '%s' still running at exit: killed\n", p->name, n ? n : "?");
      uos_thread_leave (p->th[last]);
    }
  /* Its globals and the first heap region, then the regions it grew by. */
  for (unsigned r = 0u; r <= p->nxheap; ++r)
    {
      const uint8_t* lo = (r == 0u) ? p->blk : p->xheap[r - 1u].lo;
      const uint8_t* hi = (r == 0u) ? (p->stack_blk ? p->blk + p->blk_len : p->stack_lo)
                                    : p->xheap[r - 1u].hi;
      uos_clock_sweep (sysclock.steady_list (), lo, hi);
      uos_clock_sweep (hrclock.steady_list (), lo, hi);
      uos_clock_sweep (rtclock.steady_list (), lo, hi);
    }
}

/* A native app's imports: the OS's own table first (the C++ runtime and
 * the C allocator, on the app's heap), then the µOS++ wrappers, then the
 * µOS++ API. */
static loader::result<std::uint32_t>
app_export_resolve (void*, std::string_view name)
{
  for (const app_export_t& e : g_app_exports)
    if (name == e.name)
      return static_cast<std::uint32_t> (e.addr);
  for (const uos_wrap_t& w : g_uos_wraps)
    if (name == w.name)
      return static_cast<std::uint32_t> (reinterpret_cast<uintptr_t> (w.fn));
  if (const uos_export_t* u = uos_export_find (name))
    return u->addr;
  return loader::unexpected (loader::error::SYMBOL_NOT_FOUND);
}

/* SCL hooks: its messages (e.g. "[scl] unresolved import: foo") go to the
 * shell; loads are serialised (the lock must be recursive). */
#endif /* ELF_NATIVE_RT */

/* -------------------------------------------------------------------------
 * Libraries (.LIB files, docs/libraries.md). A library is built like an
 * app, without crt0; a native app uses one by calling it: at exec, its
 * imports that the OS does not give are looked up in the .LIB files of its
 * ISA on the SD root (NAME.LIB: ARM, NAME-RV.LIB: RISC-V), and so are the
 * imports of the libraries found, in turn. They are loaded as one group
 * (scl::reloc: they may import each other, cycles too): code after the
 * app's in its app-area block, globals in the slot's library window
 * (os_config.json: lib_window_base + slot x lib_window_kb, PSRAM).
 * ------------------------------------------------------------------------- */

constexpr unsigned kMaxLibs     = 16u; /* in one app's group */
constexpr uint32_t kLibWindow   = LIB_WINDOW_KB * 1024u;
constexpr unsigned kLibWindows  = LIB_AREA_KB / LIB_WINDOW_KB;
static_assert (kMaxLibs == static_cast<unsigned> (reloc::MAX_SET),
               "kMaxLibs: one scl::reloc module set");
static_assert (LIB_WINDOW_BASE == 0x11100000u
                   && LIB_AREA_KB % LIB_WINDOW_KB == 0u && kLibWindows >= 1u
                   && kLibWindows <= 1024u,
               "the library windows: lib_area_kb / lib_window_kb in os_config.json");
/* SMMU-aliased globally shared libraries (docs/libraries.md, PIC.md section
 * 8): fixed virtual data addresses in the 15 MB window 0x6F000000-0x6FEFFFFF
 * below the top 1 MB named SHM. The first page is the fixed __unix_sys word
 * each process patches with tlb_write; the rest holds one fixed range per
 * FK_LIBSHARE unit. */
constexpr uint32_t kShareSysVa = TLB_LIB_FIXED_BASE;
constexpr uint32_t kShareVaBase = TLB_LIB_FIXED_BASE + TLB_PAGE_SIZE;
constexpr uint32_t kShareVaEnd  = TLB_LIB_FIXED_END;
static_assert (kShareSysVa == 0x6F000000u && kShareVaEnd == 0x6FF00000u,
               "the fixed shared-library data window (posix.h)");

/* The start of the slot's library window: the libraries' __unix_sys and
 * their constructors and destructors (lib_hdr_t, rv_bridge.h: a guest's
 * supervisor reads it too). In PSRAM, not SRAM: the RISC-V root's heap is
 * small. The libraries' globals follow it. */
constexpr uint32_t kLibHdrBytes = (sizeof (lib_hdr_t) + 7u) & ~7u;
static_assert (kMaxLibs == LIB_HDR_MAX, "lib_hdr_t: one entry per library of a group");

/* A process gets a library data window only when it actually uses .lib
 * libraries (FK_LIBUNIT / per-app libraries). Windows are a runtime bitmap
 * over lib_area_kb / lib_window_kb, allocated on demand and freed when the
 * process ends, independent of its process-slot index. */
static uint32_t s_lib_win_bits[(1024u + 31u) / 32u];

static int
lib_window_alloc (void)
{
  for (unsigned i = 0u; i < kLibWindows; ++i)
    if ((s_lib_win_bits[i >> 5] & (1u << (i & 31u))) == 0u)
      {
        s_lib_win_bits[i >> 5] |= 1u << (i & 31u);
        return static_cast<int> (i);
      }
  return -1;
}

static void
lib_window_release (int id)
{
  if (id >= 0 && static_cast<unsigned> (id) < kLibWindows)
    s_lib_win_bits[static_cast<unsigned> (id) >> 5]
        &= ~(1u << (static_cast<unsigned> (id) & 31u));
}

static uint8_t*
lib_window_of (const proc_slot_t* p)
{
  if (p == nullptr || p->lib_win < 0
      || static_cast<unsigned> (p->lib_win) >= kLibWindows)
    return nullptr;
  return reinterpret_cast<uint8_t*> (
      static_cast<uintptr_t> (LIB_WINDOW_BASE + static_cast<unsigned> (p->lib_win) * kLibWindow));
}

static uint8_t*
proc_lib_window_ensure (proc_slot_t* p)
{
  if (p == nullptr || p == &s_proc_dead)
    return nullptr;
  if (uint8_t* w = lib_window_of (p))
    return w;
  const int id = lib_window_alloc ();
  if (id < 0)
    return nullptr;
  p->lib_win = static_cast<int16_t> (id);
  return lib_window_of (p);
}

/* What the OS gives native libraries and apps on both roots, before the
 * C++ runtime (ARM root): the single-precision math and log of its libm
 * (a library must not link libm: errno, size). A guest's libraries get
 * them from m-arm.lib / m-riscv.lib (libs/m). */
struct lib_export_t
{
  const char* name;
  uintptr_t   addr;
};
#define LIB_EXPORT(n, f) { n, reinterpret_cast<uintptr_t> (f) }
static const lib_export_t g_lib_exports[] = {
  LIB_EXPORT ("sinf", static_cast<float (*) (float)> (::sinf)),
  LIB_EXPORT ("cosf", static_cast<float (*) (float)> (::cosf)),
  LIB_EXPORT ("logf", static_cast<float (*) (float)> (::logf)),
  LIB_EXPORT ("sqrtf", static_cast<float (*) (float)> (::sqrtf)),
  LIB_EXPORT ("log", static_cast<double (*) (double)> (::log)),
};
#undef LIB_EXPORT

static loader::result<uint32_t> guest_sup_resolve (void*, std::string_view name);

/* What runs an app gives it and its libraries: for a native app the OS's
 * exports; for a guest its supervisor's on Core 1 (arm_sup for an ARM
 * guest on the RISC-V root, rv_sup for a RISC-V guest on the ARM root). */
static loader::result<uint32_t>
os_resolve (bool guest, std::string_view name)
{
  if (guest)
    return guest_sup_resolve (nullptr, name);
  for (const lib_export_t& e : g_lib_exports)
    if (name == e.name)
      return static_cast<uint32_t> (e.addr);
#if ELF_NATIVE_RT
  return app_export_resolve (nullptr, name);
#else
  return loader::unexpected (loader::error::SYMBOL_NOT_FOUND);
#endif
}

/* A shared library already linked for a slot (a unit of the app store):
 * its directory entry and its export table in flash (exp: nexp entries of
 * { hash, address, name offset }, then the names). */
struct unit_ref_t
{
  uint32_t extent, generation;
  uint32_t exp, nexp;
  uint32_t share_va, share_bytes; /* FK_LIBSHARE fixed data VA, else 0 */
  bool     share;                 /* SMMU-aliased global unit, not per slot */
};

/* How an app and its libraries are linked (the symbol_source context). An
 * import is looked up in what runs the app (the OS, or arm_sup for an ARM
 * guest), then in the libraries linked with it (`set`), then in the shared
 * libraries already in flash (`units`). A library's __unix_sys (libunix's
 * API table pointer: libraries have no crt0) is `sys`, the word in the
 * slot's library header. Inside a group (scl::reloc, ext_first) the
 * group's modules come after all these, the app last. */
struct lib_link_t
{
  bool                     guest; /* an app of the other ISA, on Core 1 */
  uint32_t                 sys;   /* the libraries' __unix_sys: &lib_hdr_t::sys; 0: none */
  const reloc::module_set* set;   /* libraries linked before, or null */
  const unit_ref_t*        units; /* shared libraries in flash */
  unsigned                 nunits;
};

/* Given to libraries and apps without looking in a library file. */
static bool
lib_os_has (bool guest, const char* name)
{
  return std::strcmp (name, "__unix_sys") == 0 || os_resolve (guest, name).has_value ();
}

/* The hash of an exported name (FNV-1a). */
static uint32_t
sym_hash (std::string_view n)
{
  uint32_t h = 2166136261u;
  for (char c : n)
    h = (h ^ static_cast<uint8_t> (c)) * 16777619u;
  return h;
}

static uint32_t
unit_export_find (const unit_ref_t& u, std::string_view name)
{
  /* {hash, address, name offset from the table} each; the names after. */
  const uint32_t  h   = sym_hash (name);
  const uint32_t* t   = reinterpret_cast<const uint32_t*> (static_cast<uintptr_t> (u.exp));
  const char*     str = reinterpret_cast<const char*> (static_cast<uintptr_t> (u.exp));
  for (uint32_t i = 0u; i < u.nexp; ++i)
    if (t[3u * i] == h && name == std::string_view (str + t[3u * i + 2u]))
      return t[3u * i + 1u];
  return 0u;
}

static loader::result<uint32_t>
link_resolve (void* ctx, std::string_view name)
{
  const lib_link_t* l = static_cast<const lib_link_t*> (ctx);
  if (l->sys != 0u && name == "__unix_sys")
    return l->sys;
  auto r = os_resolve (l->guest, name);
  if (r)
    return r;
  if (l->set != nullptr)
    if (uint32_t a = reloc::sym (*l->set, name))
      return a;
  for (unsigned i = 0u; i < l->nunits; ++i)
    if (uint32_t a = unit_export_find (l->units[i], name))
      return a;
  return loader::unexpected (loader::error::SYMBOL_NOT_FOUND);
}

/* A read-only view of an ELF file, either in memory (RAM or flash XIP) or
 * behind a streaming byte source (an on-card file). */
struct elf_view
{
  const uint8_t*           f;
  uint32_t                 n;
  loader::byte_source*     s;

  elf_view () : f (nullptr), n (0u), s (nullptr) {}
  elf_view (const uint8_t* p, uint32_t len) : f (p), n (len), s (nullptr) {}
  explicit elf_view (loader::byte_source* src)
      : f (nullptr), n (src ? static_cast<uint32_t> (src->size ()) : 0u), s (src)
  {
  }
  uint32_t
  size () const
  {
    return n;
  }
  bool
  read (uint32_t off, void* dst, uint32_t len) const
  {
    if (off > n || len > n - off)
      return false;
    if (len == 0u)
      return true;
    if (s != nullptr)
      {
        auto r = s->read_at (off, std::span<std::byte> (static_cast<std::byte*> (dst), len));
        return static_cast<bool> (r);
      }
    std::memcpy (dst, f + off, len);
    return true;
  }
  uint32_t
  rd32 (uint32_t o) const
  {
    uint32_t v = 0u;
    if (read (o, &v, 4u))
      return v;
    return 0u;
  }
  uint32_t
  rd16 (uint32_t o) const
  {
    uint16_t v = 0u;
    if (read (o, &v, 2u))
      return v;
    return 0u;
  }
  uint32_t
  rd8 (uint32_t o) const
  {
    uint8_t v = 0u;
    if (read (o, &v, 1u))
      return v;
    return 0u;
  }
};

/* A FAT32 root file as a loader::byte_source: random reads through the
 * cluster map, one FAT sector cache, s_fs_mtx held per read. */
class fat_byte_source final : public loader::byte_source
{
public:
  fat_byte_source (fat32_file_t* file, const uint32_t* map, uint32_t count)
      : f_ (file), map_ (map), count_ (count)
  {
  }
  std::size_t
  size () const noexcept override
  {
    return f_->size;
  }
  loader::result<void>
  read_at (std::size_t offset, std::span<std::byte> out) noexcept override
  {
    if (offset > f_->size || out.size () > f_->size - offset)
      return loader::unexpected (loader::error::SHORT_READ);
    if (out.empty ())
      return {};
    s_fs_mtx.lock ();
    const int r = fat32_file_read_at (f_, map_, count_, static_cast<uint32_t> (offset),
                                      out.data (), static_cast<uint32_t> (out.size ()));
    s_fs_mtx.unlock ();
    if (r != 0)
      return loader::unexpected (loader::error::SHORT_READ);
    return {};
  }

private:
  fat32_file_t* f_;
  const uint32_t* map_;
  uint32_t count_;
};

static bool
elf_read_name (const elf_view& v, uint32_t soff, uint32_t ssize, uint32_t no, char* out,
               uint32_t cap)
{
  if (cap == 0u || no >= ssize)
    return false;
  const uint32_t take = (ssize - no < cap) ? ssize - no : cap;
  if (!v.read (soff + no, out, take))
    return false;
  for (uint32_t i = 0u; i < take; ++i)
    if (out[i] == '\0')
      return true;
  return false;
}

static bool
elf_name_equals (const elf_view& v, uint32_t soff, uint32_t ssize, uint32_t no,
                 const char* want)
{
  const size_t wlen = std::strlen (want);
  if (no >= ssize || wlen >= ssize - no)
    return false;
  char b[64];
  size_t at = 0u;
  while (at <= wlen)
    {
      uint32_t need = static_cast<uint32_t> (wlen + 1u - at);
      if (need > sizeof b)
        need = sizeof b;
      if (!v.read (soff + no + static_cast<uint32_t> (at), b, need))
        return false;
      for (uint32_t i = 0u; i < need; ++i)
        {
          const size_t k = at + i;
          if (k == wlen)
            return b[i] == '\0';
          if (b[i] != want[k])
            return false;
        }
      at += need;
    }
  return false;
}

/* Whether the ELF relocatable file has a non-empty named section (for the
 * .unix_share marker of a fixed-VA shared library). */
static bool
elf_has_section (const elf_view& f, const char* want)
{
  if (f.size () < 52u)
    return false;
  const uint32_t shoff = f.rd32 (32u), shentsize = f.rd16 (46u), shnum = f.rd16 (48u),
                 shstrndx = f.rd16 (50u);
  if (shentsize < 40u || shstrndx >= shnum || shnum == 0u)
    return false;
  const uint32_t str_sh = shoff + shstrndx * shentsize;
  if (str_sh + 40u > f.size ())
    return false;
  const uint32_t stroff = f.rd32 (str_sh + 16u);
  const uint32_t strsz  = f.rd32 (str_sh + 20u);
  if (stroff + strsz > f.size ())
    return false;
  for (uint32_t i = 0u; i < shnum; ++i)
    {
      const uint32_t sh = shoff + i * shentsize;
      if (sh + 40u > f.size ())
        return false;
      const uint32_t no = f.rd32 (sh);
      if (no >= strsz || f.rd32 (sh + 20u) == 0u)
        continue;
      if (elf_name_equals (f, stroff, strsz, no, want))
        return true;
    }
  return false;
}

/* Calls fn (name, defined) for each global or weak symbol of the ELF
 * relocatable file f; fn returns false to stop. */
template <class F>
static void
elf_each_global (const elf_view& f, F fn)
{
  const uint32_t shoff = f.rd32 (32u), shentsize = f.rd16 (46u), shnum = f.rd16 (48u);
  for (uint32_t i = 0u; i < shnum; ++i)
    {
      const uint32_t sh = shoff + i * shentsize;
      if (f.rd32 (sh + 4u) != 2u) /* SHT_SYMTAB */
        continue;
      const uint32_t off = f.rd32 (sh + 16u), size = f.rd32 (sh + 20u);
      const uint32_t ssh  = shoff + f.rd32 (sh + 24u) * shentsize;
      const uint32_t soff = f.rd32 (ssh + 16u), ssize = f.rd32 (ssh + 20u);
      if (off + size > f.size () || soff + ssize > f.size () || ssize == 0u
          || f.rd8 (soff + ssize - 1u) != 0u)
        return;
      for (uint32_t o = 16u; o + 16u <= size; o += 16u)
        {
          uint8_t        sy[16];
          if (!f.read (off + o, sy, 16u))
            return;
          const uint32_t nm = static_cast<uint32_t> (sy[0]) | (static_cast<uint32_t> (sy[1]) << 8)
                              | (static_cast<uint32_t> (sy[2]) << 16)
                              | (static_cast<uint32_t> (sy[3]) << 24);
          if ((sy[12] >> 4) == 0u || nm == 0u || nm >= ssize) /* STB_LOCAL */
            continue;
          char nb[256];
          if (!elf_read_name (f, soff, ssize, nm, nb, sizeof nb))
            continue;
          const uint32_t shndx = static_cast<uint32_t> (sy[14]) | (sy[15] << 8);
          if (!fn (nb, shndx != 0u))
            return;
        }
      return;
    }
}

static bool
elf_defines (const elf_view& f, const char* name)
{
  bool found = false;
  elf_each_global (f, [&] (const char* n, bool def) {
    found = def && std::strcmp (n, name) == 0;
    return !found;
  });
  return found;
}

struct lib_file_t
{
  char           name[FAT32_NAME_MAX];
  uint32_t       size;
  const uint8_t* f; /* read, and of the ISA; else null */
  bool           taken; /* in the app's group */
  bool           share; /* carries the .unix_share fixed-VA marker */
};

struct lib_list_t
{
  lib_file_t* v;   /* null: only count them */
  unsigned    n;
  unsigned    cap;  /* entries of v */
  const char* suf;  /* "-arm.lib" or "-riscv.lib" */
};

/* The root folder's library files of one ISA: name-arm.lib or
 * name-riscv.lib (any case). */
static void
lib_list_cb (const fat32_dirent_info_t* e, void* ctx)
{
  lib_list_t*  l   = static_cast<lib_list_t*> (ctx);
  const char*  suf = l->suf;
  const size_t n = std::strlen (e->name), ns = std::strlen (suf);
  if ((e->attr & 0x10u) != 0u || n <= ns || strcasecmp (e->name + n - ns, suf) != 0)
    return;
  if (l->v == nullptr)
    {
      l->n++;
      return;
    }
  if (l->n == l->cap) /* a file added between the two passes */
    return;
  std::snprintf (l->v[l->n].name, sizeof l->v[l->n].name, "%s", e->name);
  l->v[l->n].size = e->size;
  l->v[l->n].f     = nullptr;
  l->v[l->n].taken = false;
  l->v[l->n].share = false;
  l->n++;
}

static const char* scl_error_name (loader::error e);

/* The bytes of the SHT_ARM_EXIDX sections of one relocatable file. */
static uint32_t
elf_exidx_bytes (const elf_view& f)
{
  const uint32_t shoff = f.rd32 (32u), shentsize = f.rd16 (46u), shnum = f.rd16 (48u);
  uint32_t       n     = 0u;
  for (uint32_t i = 0u; i < shnum; ++i)
    {
      const uint32_t sh = shoff + i * shentsize;
      if (f.rd32 (sh + 4u) == 0x70000001u) /* SHT_ARM_EXIDX */
        n += f.rd32 (sh + 20u);
    }
  return n;
}

/* The libraries an app needs (lib_scan), read from the card into the app
 * area, and how they are linked:
 *   - a unit is a library, or the libraries of a cycle (they import from
 *     each other): it is linked as one group;
 *   - a library that imports from the app (what neither the OS nor a
 *     library gives, the app defines), and every library that imports
 *     from it, through others too, is linked with the app ("per app");
 *   - the others are shared: with the app store, linked once per slot
 *     and used by every app of that slot.
 * Names are looked up in the OS first, then in the libraries (the first
 * file that defines one), the app last. */
struct lib_scan_t
{
  unsigned           n; /* libraries, in the order found */
  const uint8_t*     f[kMaxLibs];
  uint32_t           size[kMaxLibs];
  uint32_t           crc[kMaxLibs];
  char               name[kMaxLibs][FAT32_NAME_MAX];
  bool               dep[kMaxLibs][kMaxLibs];   /* q imports from d */
  bool               reach[kMaxLibs][kMaxLibs]; /* q depends on d, through others too */
  bool               app_dep[kMaxLibs];         /* q imports from the app */
  bool               shared[kMaxLibs];
  bool               share[kMaxLibs]; /* the .unix_share fixed-VA marker */
  bool               unit_share[kMaxLibs]; /* unit uses fixed-VA shared data */
  uint8_t            unit[kMaxLibs]; /* q's unit */
  unsigned           nunits;
  uint8_t            uorder[kMaxLibs]; /* units, one after those it imports from */
  unsigned           napp;             /* libraries linked with the app */
  uint32_t           files_lo;         /* lowest file offset in the area */
  reloc::module_set* set[2];           /* [0]: shared libraries, [1]: the app's group */
};
static lib_scan_t s_scan;

/* The app store's copies of the library files (FK_LIBFILE, below). */
static bool           libfile_store_ok (void);
static const uint8_t* libfile_get (const char* name, uint32_t size);
static void           pins_clear (void);
static void           pins_use (uint32_t* at, unsigned cap);

/* For the app file `app` (`guest`: of the other ISA, run on Core 1): find
 * the libraries it needs, of its ISA. `area` is a workspace of `top` bytes
 * (below `top` go two module sets, then the library list and pins; without
 * the app store the library files themselves are read down to code_at).
 * -1: an error, printed. */
static int
lib_scan (const char* filename, const elf_view& app, uint8_t* area, uint32_t code_at,
          uint32_t top, bool guest, lib_scan_t* s)
{
  s->n        = 0u;
  s->nunits   = 0u;
  s->napp     = 0u;
  s->files_lo = top;
  s->set[0] = s->set[1] = nullptr;
  const bool     rv_app  = guest != (ROOT_RV != 0);
  const uint16_t machine = rv_app ? 243u : 40u;
  unsigned       need    = 0u;
  elf_each_global (app, [&] (const char* n, bool def) {
    need += (!def && !lib_os_has (guest, n)) ? 1u : 0u;
    return true;
  });
  if (need == 0u)
    return 0;

  const uint32_t set_bytes = (sizeof (reloc::module_set) + 7u) & ~7u;
  if (top < 2u * set_bytes + code_at + 4096u)
    {
      shprintf ("exec: '%s': no room in the app area to look for its libraries\n", filename);
      return -1;
    }
  const uint32_t set_at = (top - 2u * set_bytes) & ~7u;
  s->set[0]             = new (area + set_at) reloc::module_set{};
  s->set[1]             = new (area + set_at + set_bytes) reloc::module_set{};
  /* The root folder's library files: counted, then listed in the area
   * below the module sets (no fixed number, no SRAM), with the store
   * entries the exec pins next to them. */
  lib_list_t ll{ nullptr, 0u, 0u, rv_app ? "-riscv.lib" : "-arm.lib" };
  s_fs_mtx.lock ();
  (void)fat32_list_root (&g_fs, lib_list_cb, &ll);
  s_fs_mtx.unlock ();
  const unsigned nfiles   = ll.n;
  const uint32_t pins_at  = (set_at - (nfiles + kMaxLibs) * 4u) & ~7u;
  const uint32_t list_at  = (pins_at - nfiles * sizeof (lib_file_t)) & ~7u;
  if (set_at < (nfiles + kMaxLibs) * 4u + nfiles * sizeof (lib_file_t) + 16u
      || list_at < code_at + 4096u)
    {
      shprintf ("exec: '%s': no room in the app area to list its %u library files\n", filename,
                nfiles);
      return -1;
    }
  lib_file_t* const files = reinterpret_cast<lib_file_t*> (area + list_at);
  ll                      = { files, 0u, nfiles, ll.suf };
  uint32_t lo             = list_at;
  /* With the app store: each file from its copy in flash (made the first
   * time); else read into the app area, below the module sets. */
  pins_use (reinterpret_cast<uint32_t*> (area + pins_at), nfiles + kMaxLibs);
  const bool in_flash = libfile_store_ok ();
  s_fs_mtx.lock ();
  (void)fat32_list_root (&g_fs, lib_list_cb, &ll);
  s_fs_mtx.unlock ();
  for (unsigned i = 0u; i < ll.n; ++i)
    {
      const uint32_t sz = files[i].size;
      if (sz < 52u)
        {
          shprintf ("exec: '%s' (%u bytes) is not a library: not used\n", files[i].name,
                    static_cast<unsigned> (sz));
          continue;
        }
      const uint8_t* f = nullptr;
      if (in_flash)
        {
          f = libfile_get (files[i].name, sz);
          if (f == nullptr)
            {
              shprintf ("exec: '%s': no copy in the app store: not used\n", files[i].name);
              continue;
            }
        }
      else
        {
          if (sz > lo || ((lo - sz) & ~3u) < code_at + 4096u)
            {
              shprintf ("exec: '%s' (%u bytes): no room left in the app area to read it "
                        "(without the app store): not used\n",
                        files[i].name, static_cast<unsigned> (sz));
              continue;
            }
          const uint32_t at  = (lo - sz) & ~3u;
          uint32_t       got = 0u;
          s_fs_mtx.lock ();
          const int fr = fat32_read_file (&g_fs, files[i].name, area + at, sz, &got);
          s_fs_mtx.unlock ();
          if (fr != 0 || got != sz)
            {
              shprintf ("exec: cannot read '%s' (%u of %u bytes): not used\n", files[i].name,
                        static_cast<unsigned> (got), static_cast<unsigned> (sz));
              continue;
            }
          f  = area + at;
          lo = at;
        }
      const elf_view lv (f, sz);
      if (f[0] != 0x7Fu || f[1] != 'E' || f[2] != 'L' || f[3] != 'F'
          || lv.rd16 (16u) != 1u /* ET_REL */
          || lv.rd16 (18u) != machine)
        {
          shprintf ("exec: '%s' is not a library of this ISA: not used\n", files[i].name);
          continue;
        }
      files[i].f     = f;
      files[i].share = elf_has_section (lv, ".unix_share");
    }
  s->files_lo = lo;

  /* The closure: the app's imports, then those of each library taken. */
  static uint16_t order[kMaxLibs];
  std::memset (s->dep, 0, sizeof (s->dep));
  unsigned n    = 0u;
  bool     full = false;
  for (int k = -1; k < static_cast<int> (n) && !full; ++k)
    {
      const lib_file_t* m  = k < 0 ? nullptr : &files[order[k]];
      const elf_view    mv = m ? elf_view (m->f, m->size) : app;
      elf_each_global (mv, [&] (const char* sy, bool def) {
        if (def || lib_os_has (guest, sy))
          return true;
        int j = -1;
        for (unsigned q = 0u; q < n && j < 0; ++q)
          if (elf_defines (elf_view (files[order[q]].f, files[order[q]].size), sy))
            j = static_cast<int> (q);
        for (unsigned i = 0u; i < ll.n && j < 0; ++i)
          if (files[i].f && !files[i].taken
              && elf_defines (elf_view (files[i].f, files[i].size), sy))
            {
              if (n == kMaxLibs - 1u) /* the app takes one place of a group */
                {
                  full = true;
                  return false;
                }
              files[i].taken = true;
              order[n]       = static_cast<uint16_t> (i);
              j        = static_cast<int> (n++);
            }
        if (j >= 0 && k >= 0)
          s->dep[k][j] = true;
        return true; /* not found: the app, or the loader names it */
      });
    }
  if (full)
    {
      shprintf ("exec: '%s' needs more than %u libraries\n", filename, kMaxLibs - 1u);
      return -1;
    }
  s->n = n;
  for (unsigned q = 0u; q < n; ++q)
    {
      s->f[q]    = files[order[q]].f;
      s->size[q] = files[order[q]].size;
      std::snprintf (s->name[q], sizeof s->name[q], "%s", files[order[q]].name);
      s->crc[q]     = crc32_ieee (s->f[q], s->size[q]);
      s->share[q]   = files[order[q]].share;
      s->unit_share[q] = false;
    }
  if (n == 0u)
    {
      pins_clear (); /* nothing to keep: the app's code may cover the table */
      return 0;
    }

  /* What a library imports from the app: neither the OS nor a library of
   * the closure has it, the app defines it. */
  for (unsigned q = 0u; q < n; ++q)
    {
      s->app_dep[q] = false;
      elf_each_global (elf_view (s->f[q], s->size[q]), [&] (const char* sy, bool def) {
        if (def || lib_os_has (guest, sy))
          return true;
        for (unsigned d = 0u; d < n; ++d)
          if (elf_defines (elf_view (s->f[d], s->size[d]), sy))
            return true;
        if (elf_defines (app, sy))
          {
            s->app_dep[q] = true;
            return false;
          }
        return true;
      });
    }
  std::memcpy (s->reach, s->dep, sizeof (s->reach));
  for (unsigned m = 0u; m < n; ++m)
    for (unsigned q = 0u; q < n; ++q)
      if (s->reach[q][m])
        for (unsigned d = 0u; d < n; ++d)
          if (s->reach[m][d])
            s->reach[q][d] = true;
  for (unsigned q = 0u; q < n; ++q)
    {
      bool per_app = s->app_dep[q];
      for (unsigned d = 0u; d < n && !per_app; ++d)
        per_app = s->reach[q][d] && s->app_dep[d];
      s->shared[q] = !per_app;
      s->napp += per_app ? 1u : 0u;
    }
  /* Units: the cycles. */
  for (unsigned q = 0u; q < n; ++q)
    {
      unsigned u = s->nunits;
      for (unsigned p = 0u; p < q; ++p)
        if (s->reach[q][p] && s->reach[p][q])
          {
            u = s->unit[p];
            break;
          }
      s->unit[q] = static_cast<uint8_t> (u);
      if (u == s->nunits)
        s->nunits++;
    }
  /* Units in dependency order. */
  bool placed[kMaxLibs] = {};
  for (unsigned k = 0u; k < s->nunits; ++k)
    for (unsigned u = 0u; u < s->nunits; ++u)
      {
        if (placed[u])
          continue;
        bool ready = true;
        for (unsigned q = 0u; q < n && ready; ++q)
          if (s->unit[q] == u)
            for (unsigned d = 0u; d < n && ready; ++d)
              if (s->dep[q][d] && s->unit[d] != u && !placed[s->unit[d]])
                ready = false;
        if (ready)
          {
            placed[u]     = true;
            s->uorder[k] = static_cast<uint8_t> (u);
            break;
          }
      }
  /* Which units can use the SMMU-aliased fixed-VA path: every member is
   * shared and marked .unix_share, and every unit it imports from is too
   * (an import from a per-slot unit has a slot-specific address). */
  for (unsigned u = 0u; u < s->nunits; ++u)
    {
      bool sh = true, any = false;
      for (unsigned q = 0u; q < n; ++q)
        if (s->unit[q] == u)
          {
            any = true;
            sh  = sh && s->shared[q] && s->share[q];
          }
      s->unit_share[u] = any && sh;
    }
  for (bool changed = true; changed;)
    {
      changed = false;
      for (unsigned q = 0u; q < n; ++q)
        if (s->unit_share[s->unit[q]])
          for (unsigned d = 0u; d < n; ++d)
            if (s->dep[q][d] && s->unit[d] != s->unit[q] && !s->unit_share[s->unit[d]])
              {
                s->unit_share[s->unit[q]] = false;
                changed                   = true;
              }
    }
  return 0;
}

/* The libraries for which in[q], in constructor order: depth first, a
 * library after those it imports from (a cycle: in the order met). */
static unsigned
lib_ctor_order (const lib_scan_t& s, const bool* in, uint8_t* out)
{
  bool     seen[kMaxLibs] = {};
  unsigned nc             = 0u;
  auto     visit          = [&] (auto& self, unsigned q) -> void {
    if (seen[q] || !in[q])
      return;
    seen[q] = true;
    for (unsigned d = 0u; d < s.n; ++d)
      if (s.dep[q][d])
        self (self, d);
    out[nc++] = static_cast<uint8_t> (q);
  };
  for (unsigned q = 0u; q < s.n; ++q)
    visit (visit, q);
  return nc;
}

/* A module's constructor and destructor arrays: false if it has more
 * than one of either. */
static bool
module_rt (const reloc::module& m, uint32_t* ib, uint32_t* ic, uint32_t* fb, uint32_t* fc)
{
  reloc::section_range ia{}, fa{};
  const uint32_t       ni = reloc::section_ranges (m, reloc::SHT_INIT_ARRAY_TYPE, &ia, 1u);
  const uint32_t       nf = reloc::section_ranges (m, reloc::SHT_FINI_ARRAY_TYPE, &fa, 1u);
  *ib = ni ? ia.base : 0u;
  *ic = ni ? ia.size / 4u : 0u;
  *fb = nf ? fa.base : 0u;
  *fc = nf ? fa.size / 4u : 0u;
  return ni <= 1u && nf <= 1u;
}

/* What a split load of these files needs at most: the code area (their
 * sections that are not writable, the sorted .ARM.exidx table) and the
 * data area, a module's start aligned too. */
static void elf_split_bytes (const elf_view& f, uint32_t* code, uint32_t* data);
static void
lib_split_bound (const lib_scan_t& s, bool shared, uint32_t* code, uint32_t* data,
                 uint32_t* exidx)
{
  *code = *data = *exidx = 0u;
  for (unsigned q = 0u; q < s.n; ++q)
    if (s.shared[q] == shared)
      {
        uint32_t c = 0u, d = 0u;
        const elf_view v (s.f[q], s.size[q]);
        elf_split_bytes (v, &c, &d);
        *code += c + 64u;
        *data += d + 64u;
        *exidx += elf_exidx_bytes (v);
      }
}

/* Without the app store: link the app's shared libraries as one group,
 * their code at area[code_at, s.files_lo) (run where it is), their
 * globals at data_buf (data_cap bytes, the slot's window after `hdr`).
 * Fills `hdr` (their __unix_sys, constructors, unwind range); *code_used.
 * -1: an error, printed. */
static int
lib_link_shared (const char* filename, lib_scan_t& s, uint8_t* area, uint32_t code_at,
                 lib_hdr_t* hdr, uint8_t* data_buf, uint32_t data_cap, bool guest,
                 const unix_api_t* sys, uint32_t* code_used)
{
  hdr->sys   = guest ? 0u : static_cast<uint32_t> (reinterpret_cast<uintptr_t> (sys));
  hdr->nlibs = 0u;
  hdr->nx    = 0u;
  *code_used = 0u;
  static std::span<const std::byte> imgs[kMaxLibs];
  uint8_t                           mod_of[kMaxLibs];
  unsigned                          k     = 0u;
  uint32_t                          exidx = 0u;
  for (unsigned q = 0u; q < s.n; ++q)
    if (s.shared[q])
      {
        mod_of[q] = static_cast<uint8_t> (k);
        imgs[k++] = std::span<const std::byte> (reinterpret_cast<const std::byte*> (s.f[q]),
                                                s.size[q]);
        exidx += elf_exidx_bytes (elf_view (s.f[q], s.size[q]));
      }
  if (k == 0u)
    return 0;
  if (s.files_lo < code_at)
    return -1;
  lib_link_t          link{ guest, static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&hdr->sys)),
                   nullptr, nullptr, 0u };
  reloc::module_set&  ls = *s.set[0];
  const loader::error e  = reloc::load_split_set_no_init (
      std::span<const std::span<const std::byte>> (imgs, k),
      reloc::area{ std::span<std::byte> (reinterpret_cast<std::byte*> (area + code_at),
                                         s.files_lo - code_at),
                   0u },
      reloc::area{ std::span<std::byte> (reinterpret_cast<std::byte*> (data_buf), data_cap), 0u },
      loader::symbol_source{ link_resolve, &link }, ls, true);
  if (e != loader::error::OK)
    {
      shprintf ("exec: '%s': loading its libraries:", filename);
      for (unsigned q = 0u; q < s.n; ++q)
        if (s.shared[q])
          shprintf (" %s", s.name[q]);
      shprintf (": %s\n", scl_error_name (e));
      return -1;
    }
  *code_used = ls.mods[0].used;
  bool in[kMaxLibs];
  for (unsigned q = 0u; q < s.n; ++q)
    in[q] = s.shared[q];
  uint8_t        ctor[kMaxLibs];
  const unsigned nc = lib_ctor_order (s, in, ctor);
  for (unsigned c = 0u; c < nc; ++c)
    {
      uint32_t ib, ic, fb, fc;
      if (!module_rt (ls.mods[mod_of[ctor[c]]], &ib, &ic, &fb, &fc))
        {
          shprintf ("exec: '%s': more than one .init_array/.fini_array section\n",
                    s.name[ctor[c]]);
          return -1;
        }
      hdr->rt[c] = { ib, ic, fb, fc };
    }
  hdr->nlibs = nc;
  if (exidx != 0u)
    {
      const uint32_t run = ls.mods[0].code_run;
      hdr->x[0]          = { run, *code_used, run + *code_used - exidx, exidx / 8u };
      hdr->nx            = 1u;
    }
  return 0;
}

/* A guest imports its C/C++ runtime from its supervisor (Core 1): an ARM
 * guest on the RISC-V root from arm_sup (arm_sup_exports.h; the table word
 * 7 of its vector table points at), a RISC-V guest on the ARM root from
 * rv_sup (rv_sup_exports.h; the word at RV_SUP_EXPORTS_PTR). The table is
 * the count, then the addresses in the names' order. Read from the image
 * Core 0 copies to Core 1, so it can be done before Core 1 is switched. */
#define GUEST_SUP_NAME(s) #s,
#if ROOT_RV
static const char* const g_guest_sup_names[] = { ARM_SUP_EXPORTS (GUEST_SUP_NAME) };
#define GUEST_SUP_EXPORTS_PTR (GUEST_SUP_BASE + 4u * ARM_SUP_VEC_EXPORTS)
#define GUEST_SUP_API_PTR     (GUEST_SUP_BASE + 4u * ARM_SUP_VEC_API)
#else
static const char* const g_guest_sup_names[] = { RV_SUP_EXPORTS (GUEST_SUP_NAME) };
#define GUEST_SUP_EXPORTS_PTR RV_SUP_EXPORTS_PTR
#define GUEST_SUP_API_PTR     RV_SUP_API_PTR
#endif
#undef GUEST_SUP_NAME

static uint32_t
guest_sup_word (uint32_t addr)
{
  const uint32_t off = addr - GUEST_SUP_BASE;
  uint32_t       w   = 0u;
  if (off <= sizeof (GUEST_SUP_BIN) - 4u)
    std::memcpy (&w, GUEST_SUP_BIN + off, 4u);
  return w;
}

#if ROOT_RV
/* SCL's unwind registry (unwind-find-exidx.c, plain C, also built for the
 * RISC-V root): the loader records there the sorted .ARM.exidx table it
 * builds for an ARM app. Core 0 asks for it and hands it to arm_sup, whose
 * unwinder runs on Core 1. */
extern "C" uint32_t __gnu_Unwind_Find_exidx (uint32_t pc, int* pcount);
#endif

static loader::result<uint32_t>
guest_sup_resolve (void*, std::string_view name)
{
  const uint32_t tab = guest_sup_word (GUEST_SUP_EXPORTS_PTR);
  const uint32_t n   = guest_sup_word (tab);
  for (uint32_t i = 0u; i < n && i < sizeof (g_guest_sup_names) / sizeof (g_guest_sup_names[0]); ++i)
    if (name == g_guest_sup_names[i])
      return guest_sup_word (tab + 4u + 4u * i);
  return loader::unexpected (loader::error::SYMBOL_NOT_FOUND);
}

static mutex_recursive s_scl_mtx{ "scl" };
extern "C" void
scl_log_puts (const char* s)
{
  shprintf ("%s", s);
}
extern "C" void
scl_log_putc (char c)
{
  shprintf ("%c", c);
}
extern "C" void
scl_loader_lock (void)
{
  s_scl_mtx.lock ();
}
extern "C" void
scl_loader_unlock (void)
{
  s_scl_mtx.unlock ();
}

static const char*
scl_error_name (loader::error e)
{
  switch (e)
    {
    case loader::error::NOT_ELF:           return "not an ELF file";
    case loader::error::NOT_ARM32:         return "not an ARM object";
    case loader::error::BAD_SECTION:       return "not a relocatable object (build it with -r), or a bad section";
    case loader::error::SYMBOL_NOT_FOUND:  return "an import the OS does not export (name above)";
    case loader::error::UNSUPPORTED_RELOC: return "a relocation type the loader does not handle";
    case loader::error::RELOC_OVERFLOW:    return "a branch out of range (build it with -mlong-calls)";
    case loader::error::RELOC_INTERWORK:   return "an ARM/Thumb branch that needs a veneer";
    case loader::error::OUT_OF_MEMORY:     return "too big for its block, or too many sections";
    default:                               return "load error";
    }
}

/* -------------------------------------------------------------------------
 * The PSRAM app area (docs/psram_flash_apps_design.md, step 1): 512 KB of
 * PSRAM between the L2 page tables (0-512 KB) and the swap tier (1-8 MB),
 * unused before. exec reads an app's file into the top of its largest free
 * gap and places the app's code there (code, constants, unwind tables); the
 * app's globals, heap and stacks stay in its SRAM slot. Accessed through the
 * cached alias only, so both cores see the same bytes. A few blocks at once
 * (one per running app, the file while it loads, sdbench's scratch): a small
 * table of used blocks, sorted by address, first fit.
 * ------------------------------------------------------------------------- */

/* Flash: the kernel image from the start, the app store (steps 4 and 5)
 * above it. PSRAM: the app area. All from os_config.json. */
constexpr uint32_t kFlashBase     = FLASH_BASE;
constexpr uint32_t kFlashBytes    = FLASH_MB * 1024u * 1024u;
constexpr uint32_t kAppStoreBase  = APP_STORE_BASE;
constexpr uint32_t kAppStoreBytes = APP_STORE_MB * 1024u * 1024u;

constexpr uint32_t kAppAreaBase   = APP_AREA_BASE; /* cached alias */
constexpr uint32_t kAppAreaBytes  = APP_AREA_KB * 1024u;
constexpr uint32_t kAppAreaAlign  = APP_AREA_ALIGN;
constexpr unsigned kAppAreaBlocks = APP_AREA_BLOCKS;

/* A first-fit block allocator over one region: the PSRAM app area, and the
 * SRAM process pool (step 2). A small table of used blocks, sorted by
 * address; free space is the gaps between them. `align` is a power of two. */
struct blk_t
{
  uint32_t off; /* from base */
  uint32_t len;
};
struct blk_area_t
{
  uint32_t base;
  uint32_t bytes;
  uint32_t align;
  unsigned max;
  blk_t*   v; /* used blocks, sorted by off */
  unsigned n;
  mutex*   mtx; /* null: the µOS++ kernel lock (the pool on the ARM root) */
  bool     lends = false; /* its 4 KB pages are TLB frames, lent per block */
};

/* The TLB frames under [off, off + len) of an area that lends (the pool:
 * its offset 0 is the arena's frame 0). */
static void
blk_pages (uint32_t off, uint32_t len, uint32_t* first, uint32_t* n)
{
  *first = off >> 12;
  *n     = ((off + len - 1u) >> 12) - *first + 1u;
}

/* Holds the area's lock for a scope: its mutex, or the kernel lock (which
 * nests, and may be taken inside the app heaps' kernel lock). */
struct blk_guard
{
  explicit blk_guard (blk_area_t& a) : m{ a.mtx }
  {
    if (m)
      m->lock ();
    else
      k.emplace ();
  }
  ~blk_guard ()
  {
    if (m)
      m->unlock ();
  }
  blk_guard (const blk_guard&)            = delete;
  blk_guard& operator= (const blk_guard&) = delete;
  mutex*                                               m;
  std::optional<scheduler::kernel_critical_section>   k;
};

/* The largest free gap: its offset and size. Caller holds the mutex. */
static uint32_t
blk_largest_l (const blk_area_t& a, uint32_t* at)
{
  uint32_t best = 0u, best_at = 0u, cur = 0u;
  for (unsigned i = 0u; i <= a.n; ++i)
    {
      const uint32_t end = (i < a.n) ? a.v[i].off : a.bytes;
      if (end - cur > best)
        {
          best    = end - cur;
          best_at = cur;
        }
      if (i < a.n)
        cur = a.v[i].off + a.v[i].len;
    }
  *at = best_at;
  return best;
}

static uint32_t
blk_largest (blk_area_t& a, uint32_t* at)
{
  blk_guard g{ a };
  return blk_largest_l (a, at);
}

/* Reserve [off, off + len) (inside a free gap, checked by the caller). */
static uint8_t*
blk_take_l (blk_area_t& a, uint32_t off, uint32_t len)
{
  if (a.n >= a.max || len == 0u)
    return nullptr;
  if (a.lends)
    {
      uint32_t f, nf;
      blk_pages (off, len, &f, &nf);
      if (tlb_frames_lend (f, nf) != TLB_OK)
        return nullptr; /* pinned, or the TLB at its floor */
    }
  unsigned i = 0u;
  while (i < a.n && a.v[i].off < off)
    ++i;
  for (unsigned j = a.n; j > i; --j)
    a.v[j] = a.v[j - 1u];
  a.v[i] = blk_t{ off, len };
  a.n++;
  return reinterpret_cast<uint8_t*> (a.base + off);
}

/* Reserve exactly [off, off + len) if it is free (a cache entry's fixed
 * globals block). Caller holds the area's lock. */
static uint8_t*
blk_take_at_l (blk_area_t& a, uint32_t off, uint32_t len)
{
  if (len == 0u || off + len > a.bytes || (off & (a.align - 1u)) != 0u)
    return nullptr;
  for (unsigned i = 0u; i < a.n; ++i)
    if (off < a.v[i].off + a.v[i].len && a.v[i].off < off + len)
      return nullptr; /* overlaps a used block */
  return blk_take_l (a, off, len);
}

static uint8_t*
blk_take_at (blk_area_t& a, uint32_t off, uint32_t len)
{
  blk_guard g{ a };
  return blk_take_at_l (a, off, len);
}

/* The largest free gap, reserved whole (rounded down to `align`), or null
 * when it is smaller than `min`; *len: its size. */
static uint8_t*
blk_take_largest (blk_area_t& a, uint32_t min, uint32_t* len)
{
  uint8_t* r = nullptr;
  uint32_t n = 0u;
  {
    blk_guard g{ a };
    uint32_t  at = 0u;
    n            = blk_largest_l (a, &at) & ~(a.align - 1u);
    if (a.lends)
      {
        /* No more than the TLB can lend above its floor. */
        tlb_stats_t st;
        tlb_stats_get (&st);
        const uint32_t room = (kArenaFrames - st.lent_frames > kFloorFrames)
                                  ? (kArenaFrames - st.lent_frames - kFloorFrames) << 12
                                  : 0u;
        n = n < room ? n : room;
      }
    r            = (n >= min && n > 0u) ? blk_take_l (a, at, n) : nullptr;
  }
  *len = r ? n : 0u;
  return r;
}

/* First fit: `len` bytes (rounded up to `align`), or null. */
static uint8_t*
blk_alloc (blk_area_t& a, uint32_t len)
{
  len = (len + a.align - 1u) & ~(a.align - 1u);
  blk_guard g{ a };
  uint8_t*  r   = nullptr;
  uint32_t cur = 0u;
  for (unsigned i = 0u; i <= a.n && r == nullptr; ++i)
    {
      const uint32_t end = (i < a.n) ? a.v[i].off : a.bytes;
      if (end - cur >= len)
        r = blk_take_l (a, cur, len);
      if (i < a.n)
        cur = a.v[i].off + a.v[i].len;
    }
  return r;
}

/* The highest gap that fits: `len` bytes (rounded up to `align`) at its
 * end, or null. */
static uint8_t*
blk_alloc_top (blk_area_t& a, uint32_t len)
{
  len = (len + a.align - 1u) & ~(a.align - 1u);
  blk_guard g{ a };
  uint32_t  best  = 0u;
  bool      found = false;
  uint32_t  cur   = 0u;
  for (unsigned i = 0u; i <= a.n; ++i)
    {
      const uint32_t end = (i < a.n) ? a.v[i].off : a.bytes;
      if (end - cur >= len)
        {
          best  = end - len;
          found = true;
        }
      if (i < a.n)
        cur = a.v[i].off + a.v[i].len;
    }
  return found ? blk_take_l (a, best, len) : nullptr;
}

/* Diagnosis (TLB_POISON_FREE): the pid freeing pool blocks now (0: the
 * OS). Frames a block gives back carry pid << 16 | first page << 8 | pages
 * of that block, for the written-while-free report. */
static uint16_t s_free_pid;

static void
frames_tag (uint32_t off, uint32_t len)
{
  tlb_frames_free_tag ((static_cast<uint32_t> (s_free_pid) << 16)
                       | ((off / TLB_PAGE_SIZE) & 0xFFu) << 8
                       | (((len + TLB_PAGE_SIZE - 1u) / TLB_PAGE_SIZE) & 0xFFu));
}

static void
blk_free (blk_area_t& a, const void* blk)
{
  if (blk == nullptr)
    return;
  const uint32_t off = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (blk)) - a.base;
  blk_guard      g{ a };
  for (unsigned i = 0u; i < a.n; ++i)
    if (a.v[i].off == off)
      {
        if (a.lends)
          {
            uint32_t f, nf;
            blk_pages (off, a.v[i].len, &f, &nf);
            frames_tag (off, a.v[i].len);
            tlb_frames_return (f, nf);
          }
        for (unsigned j = i + 1u; j < a.n; ++j)
          a.v[j - 1u] = a.v[j];
        a.n--;
        break;
      }
}

/* Keep only the first `len` bytes of a block (rounded up to `align`). */
static void
blk_shrink (blk_area_t& a, const void* blk, uint32_t len)
{
  len = (len + a.align - 1u) & ~(a.align - 1u);
  const uint32_t off = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (blk)) - a.base;
  blk_guard      g{ a };
  for (unsigned i = 0u; i < a.n; ++i)
    if (a.v[i].off == off && len <= a.v[i].len)
      {
        if (a.lends && len != 0u)
          {
            /* The frames the block no longer covers go back. */
            const uint32_t keep = (off + len - 1u) >> 12;
            const uint32_t last = (off + a.v[i].len - 1u) >> 12;
            if (last > keep)
              {
                frames_tag (off, a.v[i].len);
                tlb_frames_return (keep + 1u, last - keep);
              }
          }
        a.v[i].len = len;
      }
}

static uint32_t
blk_used (blk_area_t& a)
{
  blk_guard g{ a };
  uint32_t  u = 0u;
  for (unsigned i = 0u; i < a.n; ++i)
    u += a.v[i].len;
  return u;
}

/* The PSRAM app area, in two parts: the code area (loaded apps, library
 * files, temporary buffers) below, and a separate cache-data area above
 * for the fixed globals blocks of cached apps. Keeping them apart stops
 * many small cached globals blocks from fragmenting the code area. */
constexpr unsigned kMaxCachedApps = 48u;
constexpr uint32_t kCacheDataBytes = 256u * 1024u;
constexpr uint32_t kCodeAreaBytes  = kAppAreaBytes - kCacheDataBytes;
static_assert (kAppAreaBytes >= kCacheDataBytes + 64u * 1024u,
               "os_config.json: app_area_kb must be at least 320 (256 KB of cached apps' globals + 64 KB of code)");
static blk_t      s_area_v[kAppAreaBlocks];
static mutex      s_area_mtx{ "app-area" };
static blk_area_t s_area{ kAppAreaBase, kCodeAreaBytes, kAppAreaAlign,
                          kAppAreaBlocks, s_area_v, 0u, &s_area_mtx };
static blk_t      s_cdata_v[kMaxCachedApps];
static blk_area_t s_cdata{ kAppAreaBase + kCodeAreaBytes, kCacheDataBytes,
                           kAppAreaAlign, kMaxCachedApps, s_cdata_v, 0u,
                           &s_area_mtx };

static bool
app_area_ok (void)
{
  return tlb_uos_psram_ok ();
}

/* -------------------------------------------------------------------------
 * The SRAM process pool (docs/psram_flash_apps_design.md, step 2). Each
 * process takes one block at exec, sized from what it needs
 * (UNIX_APP_NEEDS, or the defaults of os_config.json): its globals (and
 * its code, without PSRAM), its heap, then its main stack at the top; and a
 * second block for its second thread's stack when it calls thread_create.
 * rx / tx borrow a block too. 32-byte blocks (16-byte aligned stacks).
 * ------------------------------------------------------------------------- */
/* The most the pool can hold: the arena less the TLB's floor. */
constexpr uint32_t kPoolBytes  = kArenaBytes - kFloorFrames * 4096u;
constexpr uint32_t kPoolAlign  = 32u;
/* Per process: its block, its second thread's stack, the regions its heap
 * grew by; then rx / tx. */
constexpr unsigned kPoolBlocks = kMaxProcSlots * (4u + kHeapGrowRegions) + 8u; /* descriptor, blk, stack, thread stack, heap regions */
constexpr uint32_t kStackMax   = 64u * 1024u;          /* the loader's cap on a stack */
static blk_t       s_pool_v[kPoolBlocks];
#if ELF_NATIVE_RT
/* The kernel lock: the app heaps grow from the pool inside it. */
static blk_area_t s_pool_area{ 0u, kArenaBytes, kPoolAlign, kPoolBlocks, s_pool_v, 0u, nullptr, true };
#else
static mutex      s_pool_mtx{ "sram-pool" };
static blk_area_t s_pool_area{ 0u, kArenaBytes, kPoolAlign, kPoolBlocks, s_pool_v, 0u, &s_pool_mtx, true };
#endif

static blk_area_t&
pool (void)
{
  s_pool_area.base = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (s_sram));
  return s_pool_area;
}

/* A temporary buffer for a streaming link (the app-area code region first,
 * so it does not take SRAM from the process pool; fall back to the pool). */
struct tmp_mem
{
  uint8_t* p = nullptr;
  bool     in_area = false;
  tmp_mem () = default;
  explicit tmp_mem (uint32_t bytes)
  {
    if (bytes == 0u)
      return;
    if (app_area_ok ())
      {
        p = blk_alloc (s_area, bytes);
        if (p != nullptr)
          {
            in_area = true;
            return;
          }
      }
    p = blk_alloc (pool (), bytes);
  }
  ~tmp_mem ()
  {
    if (p != nullptr)
      blk_free (in_area ? s_area : pool (), p);
  }
  tmp_mem (const tmp_mem&) = delete;
  tmp_mem& operator= (const tmp_mem&) = delete;
  explicit operator bool () const { return p != nullptr; }
};

/* A big temporary (a flash object header, a library link result) in a
 * pool block while it is in scope, not in .bss nor on the shell's stack:
 * the RISC-V root's µOS++ heap is the RAM left after .bss, and its threads'
 * stacks come from it. Null (`!t.p`) when the pool is full. */
template <typename T>
struct pool_tmp
{
  static_assert (std::is_trivially_destructible_v<T>, "freed without a destructor");
  T* p;
  pool_tmp () : p (reinterpret_cast<T*> (blk_alloc (pool (), sizeof (T))))
  {
    if (p != nullptr)
      new (p) T{};
  }
  ~pool_tmp ()
  {
    if (p != nullptr)
      blk_free (pool (), p);
  }
  pool_tmp (const pool_tmp&)            = delete;
  pool_tmp& operator= (const pool_tmp&) = delete;
};

#if ELF_NATIVE_RT
/* The PSRAM heap area (os_config.json psram_heap_kb, ARM root): native
 * apps' heaps grow there when the SRAM pool is full. Cached alias; slower
 * than SRAM (it shares the 16 KB XIP cache with code), much faster than
 * VRAM. */
constexpr uint32_t kPsramHeapBase   = PSRAM_HEAP_BASE;
constexpr uint32_t kPsramHeapBytes  = PSRAM_HEAP_ROOT_KB * 1024u;
constexpr unsigned kPsramHeapBlocks = kMaxProcSlots * (kHeapGrowRegions + 1u); /* heap regions, blk */
static_assert (kPsramHeapBase - 0x11000000u + kPsramHeapBytes + CODE_ARENA_KB * 1024u
                   + CODE_ARENA_META_KB * 1024u
                   == TLB_PSRAM_SWAP_OFF,
               "the PSRAM heap area, code arena and code metadata end where the swap tier starts");
static blk_t      s_pheap_v[kPsramHeapBlocks];
static blk_area_t s_pheap{ kPsramHeapBase, kPsramHeapBytes, 32u, kPsramHeapBlocks,
                           s_pheap_v,      0u,              nullptr };

static bool
psram_heap_ok (void)
{
  return kPsramHeapBytes != 0u && tlb_uos_psram_ok ();
}

/* A process's piece of the SRAM pool, placed by size so big holes stay
 * big (docs/dynamic_design.md 10.3): a small one (below kSmallBlk) in the
 * highest gap that fits, packed at the top with the other small ones; a
 * big one first fit from the bottom. */
constexpr uint32_t kSmallBlk = 8u * 1024u;
static uint8_t*
pool_take (uint32_t len)
{
  return len < kSmallBlk ? blk_alloc_top (pool (), len) : blk_alloc (pool (), len);
}

/* The globals + heap block: the pool, else (ARM root) the PSRAM heap
 * area, as the heap's grown regions (docs/dynamic_design.md 10.3, 5). A
 * stack never goes to PSRAM: the flash writer runs on its caller's stack
 * (an app may exec) while PSRAM cannot be reached. */
static uint8_t*
proc_take_data (proc_slot_t* p, uint32_t len)
{
  p->blk_area = &pool ();
  if (uint8_t* b = pool_take (len))
    return b;
  if (!psram_heap_ok ())
    return nullptr;
  p->blk_area = &s_pheap;
  return blk_alloc (s_pheap, len);
}

/* A process's globals + heap block and its stack block (both null on
 * failure: nothing kept). The bigger first, while the pool is least cut. */
static bool
proc_take_sram (proc_slot_t* p, uint32_t data_len, uint32_t stack_len)
{
  const uint32_t d = data_len ? data_len : 32u;
  if (d >= stack_len)
    {
      p->blk       = proc_take_data (p, d);
      p->stack_blk = p->blk ? pool_take (stack_len) : nullptr;
    }
  else
    {
      p->stack_blk = pool_take (stack_len);
      p->blk       = p->stack_blk ? proc_take_data (p, d) : nullptr;
    }
  if (p->blk == nullptr || p->stack_blk == nullptr)
    {
      if (p->blk != nullptr)
        blk_free (*p->blk_area, p->blk);
      blk_free (pool (), p->stack_blk);
      p->blk = p->stack_blk = nullptr;
      p->blk_area           = nullptr;
      return false;
    }
  p->blk_len = data_len;
  return true;
}

static void
proc_free_sram (proc_slot_t* p)
{
  if (p->blk != nullptr)
    blk_free (p->blk_area ? *p->blk_area : pool (), p->blk);
  blk_free (pool (), p->stack_blk);
  p->blk = p->stack_blk = nullptr;
  p->blk_area           = nullptr;
}

/* Process descriptors: allocated from the SRAM pool at admission (so an
 * idle system pays nothing for them and the pool is one shared budget),
 * zeroed, indexed by a small trap-safe pointer table, and freed on reap. */
static proc_slot_t*
proc_desc_acquire (unsigned slot)
{
  if (slot >= kMaxProcSlots || s_procs[slot] != nullptr)
    return nullptr;
  void* m = blk_alloc (pool (), sizeof (proc_slot_t));
  if (m == nullptr)
    return nullptr;
  std::memset (m, 0, sizeof (proc_slot_t));
  proc_slot_t* p = static_cast<proc_slot_t*> (m);
  p->lib_win    = -1;
  p->guest_task = 0xFFu;
  p->slot_idx   = slot;
  s_procs[slot] = p;
  return p;
}

static void
proc_desc_release (unsigned slot)
{
  if (slot >= kMaxProcSlots)
    return;
  proc_slot_t* p = s_procs[slot];
  if (p == nullptr)
    return;
  lib_window_release (p->lib_win);
  p->lib_win    = -1;
  p->active     = false;
  s_procs[slot] = nullptr;
  blk_free (pool (), p);
}

/* A native app's heap grows from the SRAM pool, then from PSRAM: `len`
 * from either before `need` from either, so a region stays in SRAM when
 * only a smaller one fits there. */
static uint8_t*
heap_grow_take (uint32_t len, uint32_t need, uint32_t* got, blk_area_t** area)
{
  blk_area_t* const order[2] = { &pool (), psram_heap_ok () ? &s_pheap : nullptr };
  for (blk_area_t* a : order)
    {
      if (a == nullptr)
        continue;
      for (uint32_t n : { len, need })
        {
          if (n < need)
            continue;
          if (uint8_t* b = blk_alloc (*a, n))
            {
              *got  = (n + a->align - 1u) & ~(a->align - 1u);
              *area = a;
              return b;
            }
        }
    }
  return nullptr;
}

static void
heap_grow_give (blk_area_t* area, void* blk)
{
  if (area != nullptr)
    blk_free (*area, blk);
}
#endif

/* A pool block held for the rest of a scope (rx / tx). */
struct pool_hold
{
  uint8_t* blk = nullptr;
  ~pool_hold () { blk_free (pool (), blk); }
};

/* Write back and drop the XIP cache lines of [addr, addr + len) (cached
 * PSRAM / flash alias): before the same memory is used through the
 * uncached alias (sdbench's DMA). The RP2350's maintenance window
 * (0x18000000 + offset): op 3 = clean by address, 2 = invalidate. */
static void
xip_cache_clean_invalidate (uint32_t addr, uint32_t len)
{
  const uint32_t off = (addr - 0x10000000u) & ~7u;
  const uint32_t end = addr - 0x10000000u + len;
  for (uint32_t o = off; o < end; o += 8u)
    *reinterpret_cast<volatile uint8_t*> (0x18000000u + o + 3u) = 0u;
  for (uint32_t o = off; o < end; o += 8u)
    *reinterpret_cast<volatile uint8_t*> (0x18000000u + o + 2u) = 0u;
  cpu_mb ();
}

/* -------------------------------------------------------------------------
 * Code-VMEM manager (code-vmem-smmu.md): runtime instance, cache/backing
 * callbacks and a native `codetest` probe. Enabled only when
 * code_arena_kb > 0; the default configuration (0) compiles none of this.
 *
 * The probe installs one page containing a tiny function (`return 42`) into
 * the executable PSRAM arena. The page starts as repeated trap opcodes, so
 * the first call traps; the ARM UsageFault/RISC-V illegal-instruction hook
 * calls code_vmem_fault(), installs the page into the same address, cleans
 * and invalidates the XIP cache lines, and returns to the same PC.
 * ------------------------------------------------------------------------- */
#if CODE_ARENA_PAGES > 0
static code_vmem_t s_code_vm;
static bool        s_code_vm_ready;

/* Opaque probe backing reference; real paged apps register a backing map
 * below (one contiguous PSRAM block per live paged app for this slice). */
static constexpr uint32_t kCodeProbeBackingRef = 0x43565047u; /* "CVPG" */
static constexpr uint16_t kCodeProbeOwner      = 0x4356u;     /* "CV" */

struct code_backing_map_t
{
  uint32_t       token;
  uint32_t       pages;      /* token range: includes reserved unused pages */
  uint32_t       code_pages; /* backed pages (0: only the RAM fallback) */
  const uint8_t* base;       /* PSRAM backing block (fallback path), or null */
  uint32_t       flash_off;  /* app-store offset of page 0 (Flash backing), */
  uint32_t       crc_off;    /* app-store offset of page CRC table, or 0 */
  bool           used;
};
static code_backing_map_t s_code_backings[kMaxProcSlots * 2u + 4u];
static unsigned           s_code_backing_seq;

static uint32_t
code_backing_add (const uint8_t* base, uint32_t pages, uint32_t code_pages)
{
  for (auto& m : s_code_backings)
    if (!m.used)
      {
        m.token      = 0x80000000u + (++s_code_backing_seq << 16);
        m.pages      = pages;
        m.code_pages = code_pages;
        m.base       = base;
        m.flash_off  = 0u;
        m.crc_off    = 0u;
        m.used       = true;
        return m.token;
      }
  return 0u;
}

/* A persistent Flash-backed page image: code_backing_set_flash() fills in
 * the extent + code_off once the extent has been allocated. `pages` is the
 * token range (main span + reserved overlay window), `code_pages` the
 * number of real flash-backed pages in this image. */
static uint32_t
code_backing_add_flash (uint32_t pages, uint32_t code_pages)
{
  return code_backing_add (nullptr, pages, code_pages);
}

static void
code_backing_set_flash (uint32_t token, uint32_t flash_off, uint32_t crc_off)
{
  for (auto& m : s_code_backings)
    if (m.used && m.token == token)
      {
        m.flash_off = flash_off;
        m.crc_off   = crc_off;
        m.base      = nullptr;
        return;
      }
}

static void
code_backing_remove (uint32_t token)
{
  if (token == 0u)
    return;
  for (auto& m : s_code_backings)
    if (m.used && m.token == token)
      {
        m.used      = false;
        m.token     = 0u;
        m.base      = nullptr;
        m.flash_off  = 0u;
        m.crc_off    = 0u;
        m.pages      = 0u;
        m.code_pages = 0u;
        return;
      }
}

static int
code_vm_read_page (void*, uint32_t backing_ref, void* dst)
{
  if (backing_ref == kCodeProbeBackingRef)
    {
      uint8_t* p = static_cast<uint8_t*> (dst);
      std::memset (p, 0, CODE_VMEM_PAGE_SIZE);
#if ROOT_RV
      /* addi a0, zero, 42; ret */
      p[0] = 0x13u;
      p[1] = 0x05u;
      p[2] = 0xA0u;
      p[3] = 0x02u;
      p[4] = 0x67u;
      p[5] = 0x80u;
      p[6] = 0x00u;
      p[7] = 0x00u;
#else
      /* movs r0, #42; bx lr (Thumb) */
      p[0] = 0x2Au;
      p[1] = 0x20u;
      p[2] = 0x70u;
      p[3] = 0x47u;
#endif
      return 0;
    }
  for (const auto& m : s_code_backings)
    if (m.used && backing_ref >= m.token && backing_ref < m.token + m.pages)
      {
        const uint32_t idx = backing_ref - m.token;
        if (idx >= m.code_pages)
          return -1;
        if (m.flash_off != 0u)
          {
            /* Flash XIP -> SRAM staging (dst is the code manager's staging
             * buffer); install_page then copies SRAM -> cached PSRAM. The
             * persistent per-page CRC manifest is verified before install. */
            const uint8_t* const from = reinterpret_cast<const uint8_t*> (
                kAppStoreBase + m.flash_off + idx * CODE_VMEM_PAGE_SIZE);
            std::memcpy (dst, from, CODE_VMEM_PAGE_SIZE);
            if (m.crc_off != 0u)
              {
                const uint32_t want = *reinterpret_cast<const uint32_t*> (
                    kAppStoreBase + m.crc_off + idx * 4u);
                if (code_vmem_crc32 (dst, CODE_VMEM_PAGE_SIZE) != want)
                  return -1;
              }
            return 0;
          }
        if (m.base == nullptr)
          return -1;
        std::memcpy (dst, m.base + idx * CODE_VMEM_PAGE_SIZE, CODE_VMEM_PAGE_SIZE);
        return 0;
      }
  return -1;
}

static int
code_vm_install_page (void*, uintptr_t dst_addr, const void* src, uint32_t len)
{
  if (len != CODE_VMEM_PAGE_SIZE)
    return -1;
  void* const dst = reinterpret_cast<void*> (dst_addr);
  std::memcpy (dst, src, len);
  const uint32_t addr = static_cast<uint32_t> (dst_addr);
  const uint32_t off  = (addr - 0x10000000u) & ~7u;
  const uint32_t end  = addr - 0x10000000u + len;
#if ROOT_RV
  __asm__ volatile ("fence iorw, iorw" ::: "memory");
#else
  __asm__ volatile ("dmb sy" ::: "memory");
#endif
  for (uint32_t o = off; o < end; o += 8u)
    *reinterpret_cast<volatile uint8_t*> (0x18000000u + o + 3u) = 0u;
#if ROOT_RV
  __asm__ volatile ("fence iorw, iorw" ::: "memory");
#else
  __asm__ volatile ("dsb sy" ::: "memory");
#endif
  for (uint32_t o = off; o < end; o += 8u)
    *reinterpret_cast<volatile uint8_t*> (0x18000000u + o + 2u) = 0u;
#if ROOT_RV
  __asm__ volatile ("fence iorw, iorw" ::: "memory");
#else
  __asm__ volatile ("dsb sy" ::: "memory");
#endif
  cpu_sync_i ();
  return 0;
}

static int
code_vm_verify_page (void*, uintptr_t dst_addr, const void* src, uint32_t len)
{
  return std::memcmp (reinterpret_cast<const void*> (dst_addr), src, len) == 0
             ? 0
             : -1;
}

/* Eviction safety: a page goes back to trap stubs only while its app
 * cannot be executing it:
 *   - during a code fault (s_code_in_fault): the LRU evicts only pages of
 *     the faulting app, which is stopped at the faulting PC (a native app
 *     on its own core; a guest task blocked in the fault RPC);
 *   - at the app's safe point (s_code_safe_owner): its own thread in a
 *     system call (native), or Core 0 serving its RPC (guest).
 * Anything else -- the shell writing stubs while the app runs on the other
 * core -- could leave the app a half-old, half-stub instruction; refused.
 * Only RX pages of a single-threaded native paged app, or of a guest task,
 * qualify; fixed/rodata pages are pinned (mark_resident). Both flags are
 * read and written under tlb_port_lock. */
static bool     s_code_in_fault;
static uint16_t s_code_safe_owner;
constexpr uint32_t kCodeEvictLru = 0xFFFFFFFFu;

static int
code_vm_can_evict (void*, uint16_t owner, uint32_t span_page)
{
  if (owner == 0u || owner > kMaxProcSlots)
    return 0;
  if (!s_code_in_fault && owner != s_code_safe_owner)
    return 0;
  const proc_slot_t* p = proc_at (owner - 1u);
  if (!p->active || !p->code_paged || span_page >= p->code_span_pages)
    return 0;
  if ((p->code_fixed_map[span_page >> 3] & (1u << (span_page & 7u))) != 0u)
    return 0;
  if (p->is_guest)
    return 1;
  if (p->worker_active)
    return 0;
  for (unsigned t = 1u; t < kMaxThreadsPerProc; ++t)
    if (p->th[t] != nullptr)
      return 0;
  return 1;
}

/* Fault timing and BUSY retry diagnostics (cycles from app_cycles(), which
 * is the CPU cycle counter; converted with app_cpu_hz()). */
static uint32_t s_code_fault_count;
static uint32_t s_code_fault_us;
static uint32_t s_code_fault_max_us;
static uint32_t s_code_busy_retries;
static uint32_t s_code_last_fault_us;
static uint32_t s_code_fault_failures;
static uintptr_t s_code_last_fault_pc;
static uint8_t s_code_last_fault_result;

static void
code_note_fault (uint32_t cycles, code_fault_result_t result)
{
  const uint32_t hz = app_cpu_hz ();
  uint32_t       us = (hz != 0u) ? static_cast<uint32_t> (
                            (uint64_t (cycles) * 1000000u) / hz)
                                 : 0u;
  s_code_last_fault_us = us;
  if (result == CODE_FAULT_LOADED)
    {
      s_code_fault_count++;
      s_code_fault_us += us;
      if (us > s_code_fault_max_us)
        s_code_fault_max_us = us;
    }
}

static int
code_handle_fault_pc (uintptr_t pc)
{
  if (!s_code_vm_ready)
    return 0;
  const uint32_t t0 = app_cycles ();
  code_fault_result_t r = CODE_FAULT_INVAL;
  for (unsigned tries = 0u; tries < 100000u; ++tries)
    {
      const uint32_t s = tlb_port_lock ();
      s_code_in_fault  = true;
      r                = code_vmem_fault (&s_code_vm, pc);
      s_code_in_fault  = false;
      tlb_port_unlock (s);
      if (r != CODE_FAULT_BUSY)
        break;
      s_code_busy_retries++;
      /* The other core is still installing the page. Spin briefly without
       * the global lock so it can finish; do not treat BUSY as an app fault. */
      volatile unsigned spin = 0u;
      while (spin < 64u)
        spin = spin + 1u;
    }
  if (r == CODE_FAULT_LOADED)
    code_note_fault (app_cycles () - t0, r);
  else if (r != CODE_FAULT_REAL && r != CODE_FAULT_NOT_ARENA)
    {
      s_code_fault_failures++;
      s_code_last_fault_pc     = pc;
      s_code_last_fault_result = static_cast<uint8_t> (r);
    }
  return r == CODE_FAULT_LOADED ? 1 : 0;
}

/* Carry out a pending `code evict` for p: called where p cannot be running
 * its own code (its thread in sleep / yield / should_stop, or Core 0 serving
 * its guest RPC). */
static void
code_evict_safe_point (proc_slot_t* p)
{
  if (p == nullptr || p->code_evict_req == 0u || !s_code_vm_ready)
    return;
  const uint32_t s   = tlb_port_lock ();
  const uint32_t req = p->code_evict_req;
  if (req != 0u && p->code_paged && p->code_owner != 0u)
    {
      s_code_safe_owner = p->code_owner;
      const int r = (req == kCodeEvictLru)
                        ? code_vmem_evict_lru (&s_code_vm, p->code_owner, 0xFFFFFFFFu)
                        : code_vmem_evict_page (&s_code_vm, p->code_owner, req - 1u);
      s_code_safe_owner = 0u;
      p->code_evict_rc  = r;
      cpu_mb ();
      p->code_evict_req = 0u;
    }
  tlb_port_unlock (s);
}

static bool
code_vm_ensure (void)
{
  if (s_code_vm_ready)
    return true;
  if (!tlb_uos_psram_ok ())
    return false;
  const code_vmem_ops_t ops = { code_vm_read_page, code_vm_install_page,
                                code_vm_verify_page, code_vm_can_evict };
  return code_vmem_init (
             &s_code_vm, CODE_ARENA_BASE, CODE_ARENA_PAGES,
             reinterpret_cast<code_page_t*> (
                 static_cast<uintptr_t> (CODE_ARENA_DESC_BASE)),
#if ROOT_RV
             CODE_VMEM_ISA_RISCV,
#else
             CODE_VMEM_ISA_ARM,
#endif
             s_code_stage, &ops, nullptr)
             == CODE_VMEM_OK
         && (s_code_vm_ready = true);
}

static bool
code_arena_usable (void)
{
  return tlb_uos_psram_ok () && code_vm_ensure ();
}

#if ROOT_RV
extern "C" int
tlb_code_fault_rv (uintptr_t pc, uint64_t mcause)
{
  if (!s_code_vm_ready || (mcause != 2u && mcause != 3u))
    return 0;
  return code_handle_fault_pc (pc);
}
#else
extern "C" int
tlb_usagefault_hook (unsigned long* frame)
{
  if (!s_code_vm_ready || frame == nullptr)
    return 0;
  if (code_handle_fault_pc (static_cast<uintptr_t> (frame[6])) == 0)
    return 0;
  /* Clear UsageFault UNDEFINSTR (CFSR bit 16, write one to clear). */
  *reinterpret_cast<volatile uint32_t*> (0xE000ED28u) = 1u << 16;
  __asm__ volatile ("dsb sy\n\tisb" ::: "memory");
  return 1;
}
#endif

static int
cmd_codetest (void)
{
  if (!code_vm_ensure ())
    {
      shprintf ("  codetest: code arena unavailable (PSRAM off or bad layout)\n");
      return -1;
    }
  (void)code_vmem_free_span (&s_code_vm, kCodeProbeOwner);
  code_vmem_stats_t before;
  code_vmem_stats_get (&s_code_vm, &before);
  uintptr_t base = 0u;
  int       rc   = code_vmem_alloc_span (&s_code_vm, kCodeProbeOwner, 1u,
                                         kCodeProbeBackingRef, &base);
  if (rc != CODE_VMEM_OK)
    {
      shprintf ("  codetest: alloc failed (%d)\n", rc);
      return -1;
    }
#if !ROOT_RV
  /* Make sure UsageFault is enabled (SHCSR bit 18; else UNDEFINSTR escalates). */
  *reinterpret_cast<volatile uint32_t*> (0xE000ED24u) |= 1u << 18;
  __asm__ volatile ("dsb sy\n\tisb" ::: "memory");
  int (*fn) (void) = reinterpret_cast<int (*) (void)> (base | 1u);
#else
  int (*fn) (void) = reinterpret_cast<int (*) (void)> (base);
#endif
  const int value = fn ();
  code_vmem_stats_t after;
  code_vmem_stats_get (&s_code_vm, &after);
  const bool loaded = (value == 42)
                      && (after.loads == before.loads + 1u)
                      && (after.faults == before.faults + 1u)
                      && (after.resident_pages == 1u)
                      && (code_vmem_page_state (&s_code_vm, base)
                          == CODE_PAGE_RESIDENT);
  const int frc = code_vmem_free_span (&s_code_vm, kCodeProbeOwner);
  const uint16_t first
      = *reinterpret_cast<const volatile uint16_t*> (base);
  const bool freed = (frc == CODE_VMEM_OK)
                     && (code_vmem_page_state (&s_code_vm, base)
                         == CODE_PAGE_FREE)
                     && (first
                         == code_vmem_trap_halfword (
#if ROOT_RV
                             CODE_VMEM_ISA_RISCV
#else
                             CODE_VMEM_ISA_ARM
#endif
                             ));
  shprintf ("  codetest: page-in=%s value=%d loads=%lu faults=%lu free=%s\n",
            loaded ? "OK" : "FAIL", value,
            static_cast<unsigned long> (after.loads - before.loads),
            static_cast<unsigned long> (after.faults - before.faults),
            freed ? "OK" : "FAIL");
  return (loaded && freed) ? 0 : -1;
}
static int
cmd_code (int argc, char* argv[])
{
  if (!code_vm_ensure ())
    {
      shprintf ("  code: code arena unavailable (PSRAM off or bad layout)\n");
      return -1;
    }
  if (argc >= 3 && std::strcmp (argv[1], "limit") == 0)
    {
      const uint32_t n = static_cast<uint32_t> (std::strtoul (argv[2], nullptr, 10));
      (void)code_vmem_set_evict_limit (&s_code_vm, n);
      shprintf ("  code: resident limit per owner = %lu (%s)\n",
                static_cast<unsigned long> (n), n ? "LRU eviction on" : "off");
      return 0;
    }
  if (argc >= 2 && std::strcmp (argv[1], "reset") == 0)
    {
      s_code_fault_count = 0u;
      s_code_fault_us = 0u;
      s_code_fault_max_us = 0u;
      s_code_busy_retries = 0u;
      s_code_last_fault_us = 0u;
      s_code_fault_failures = 0u;
      s_code_last_fault_pc = 0u;
      s_code_last_fault_result = 0u;
      shprintf ("  code: timing and fault diagnostics reset\n");
      return 0;
    }
  if (argc >= 3 && std::strcmp (argv[1], "evict") == 0)
    {
      const uint32_t pid = static_cast<uint32_t> (std::strtoul (argv[2], nullptr, 10));
      uint16_t       owner = 0u;
      proc_slot_t*   tp    = nullptr;
      for (unsigned i = 0u; i < kMaxProcSlots; ++i)
        if (proc_at (i)->active && proc_at (i)->pid == pid && proc_at (i)->code_paged)
          {
            tp    = proc_at (i);
            owner = tp->code_owner;
            break;
          }
      if (owner == 0u)
        {
          shprintf ("  code evict: no live paged process with pid %lu\n",
                    static_cast<unsigned long> (pid));
          return -1;
        }
      /* The app evicts at its next safe point (a system call, or its next
       * guest RPC): the shell never writes stubs into code it may run. */
      {
        const uint32_t lk = tlb_port_lock ();
        tp->code_evict_rc  = CODE_VMEM_E_BUSY;
        tp->code_evict_req = (argc >= 4)
                                 ? 1u + static_cast<uint32_t> (std::strtoul (argv[3], nullptr, 10))
                                 : kCodeEvictLru;
        tlb_port_unlock (lk);
      }
      for (unsigned t = 0u; t < 100u && tp->code_evict_req != 0u; ++t)
        sysclock.sleep_for (5);
      int r;
      {
        const uint32_t lk = tlb_port_lock ();
        if (tp->code_evict_req != 0u)
          {
            tp->code_evict_req = 0u; /* no safe point in 500 ms: withdrawn */
            r                  = CODE_VMEM_E_BUSY;
          }
        else
          r = tp->code_evict_rc;
        tlb_port_unlock (lk);
      }
      shprintf ("  code evict: pid %lu owner %u -> %s (%d)\n",
                static_cast<unsigned long> (pid), static_cast<unsigned> (owner),
                r == CODE_VMEM_OK ? "evicted"
                : r == CODE_VMEM_E_NOTFOUND ? "not evictable"
                : r == CODE_VMEM_E_BUSY ? "busy (no system call in 500 ms)"
                                        : "error",
                r);
      return r == CODE_VMEM_OK ? 0 : -1;
    }
  if (argc >= 2 && std::strcmp (argv[1], "info") != 0
      && std::strcmp (argv[1], "stats") != 0)
    {
      shprintf ("  usage: code [info|stats|limit <n>|evict <pid> [page]|reset]\n");
      return -1;
    }
  code_vmem_stats_t cs;
  code_vmem_stats_get (&s_code_vm, &cs);
  shprintf ("  Code Arena : %lu pages (%lu KB) base 0x%08lx, free %lu stubbed %lu resident %lu loading %lu faulted %lu\n",
            static_cast<unsigned long> (cs.total_pages),
            static_cast<unsigned long> (cs.total_pages * 4u),
            static_cast<unsigned long> (CODE_ARENA_BASE),
            static_cast<unsigned long> (cs.free_pages),
            static_cast<unsigned long> (cs.stubbed_pages),
            static_cast<unsigned long> (cs.resident_pages),
            static_cast<unsigned long> (cs.loading_pages),
            static_cast<unsigned long> (cs.faulted_pages));
  shprintf ("  Code Stats : spans %lu/%lu faults %lu loads %lu failures %lu evictions %lu busy %lu limit %lu\n",
            static_cast<unsigned long> (cs.alloc_spans),
            static_cast<unsigned long> (cs.free_spans),
            static_cast<unsigned long> (cs.faults),
            static_cast<unsigned long> (cs.loads),
            static_cast<unsigned long> (cs.load_failures),
            static_cast<unsigned long> (cs.evictions),
            static_cast<unsigned long> (cs.busy),
            static_cast<unsigned long> (s_code_vm.evict_limit));
  const uint32_t avg = s_code_fault_count ? s_code_fault_us / s_code_fault_count : 0u;
  shprintf ("  Code Timing: page-ins %lu avg %lu us max %lu us last %lu us, busy retries %lu\n",
            static_cast<unsigned long> (s_code_fault_count),
            static_cast<unsigned long> (avg),
            static_cast<unsigned long> (s_code_fault_max_us),
            static_cast<unsigned long> (s_code_last_fault_us),
            static_cast<unsigned long> (s_code_busy_retries));
  shprintf ("  Code Diag  : failures %lu last pc 0x%08lx result %u%s\n",
            static_cast<unsigned long> (s_code_fault_failures),
            static_cast<unsigned long> (s_code_last_fault_pc),
            static_cast<unsigned> (s_code_last_fault_result),
            s_code_fault_failures == 0u ? " (none)" : "");
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active && proc_at (i)->code_paged)
      {
        const proc_slot_t* p = proc_at (i);
        const uint32_t first
            = p->code_owner ? (static_cast<uint32_t> ((p->code_base - CODE_ARENA_BASE)
                                                      >> TLB_PAGE_SHIFT))
                            : 0u;
        uint32_t res = 0u, fx = 0u;
        if (p->code_owner != 0u)
          for (uint32_t j = 0u; j < p->code_span_pages; ++j)
            {
              const code_page_t& pg = s_code_vm.pages[first + j];
              if (pg.state == CODE_PAGE_RESIDENT)
                res++;
              if ((p->code_fixed_map[j >> 3] & (1u << (j & 7u))) != 0u)
                fx++;
            }
        shprintf ("    pid %lu %-18s owner %u base 0x%08lx pages %u rx %u fixed %u resident %u\n",
                  static_cast<unsigned long> (p->pid), p->name,
                  static_cast<unsigned> (p->code_owner),
                  static_cast<unsigned long> (p->code_base),
                  static_cast<unsigned> (p->code_span_pages),
                  static_cast<unsigned> (p->code_rx_pages),
                  static_cast<unsigned> (fx), static_cast<unsigned> (res));
      }
  return 0;
}

#else /* CODE_ARENA_PAGES == 0 */
static int
cmd_code (int, char**)
{
  shprintf ("  code: code arena disabled (set code_arena_kb > 0 in os_config.json)\n");
  return -1;
}
static int
cmd_codetest (void)
{
  shprintf ("  codetest: code arena disabled (set code_arena_kb > 0 in os_config.json)\n");
  return -1;
}
#endif /* CODE_ARENA_PAGES > 0 */

/* -------------------------------------------------------------------------
 * The flash app store (docs/psram_flash_apps_design.md, steps 3 to 5):
 * a directory of cached apps (code + constants + initial globals) and data
 * files, in the 12 MB above the kernel image. The code of a cached app is
 * linked for its flash address and runs in place; its globals live in a
 * fixed PSRAM app-area block recorded in its directory entry.
 *
 * Directory: two alternating copies of 16 KB (256 entries of 64 B, entry 0
 * the superblock). Extents follow at 32 KB, 4 KB aligned; the last 4 KB is
 * the writer's scratch sector. An entry is written last, with its CRC, so
 * a power cut leaves either the old directory or the new one.
 * ------------------------------------------------------------------------- */

constexpr uint32_t kFlashDirBytes = 16u * 1024u;
constexpr uint32_t kFlashDirEntries = kFlashDirBytes / 64u; /* 256, incl. superblock */
constexpr uint32_t kFlashExtentBase = 2u * kFlashDirBytes;
constexpr uint32_t kFlashScratchOff = kAppStoreBytes - MU_FLASH_SECTOR;
constexpr uint32_t kFlashExtentLimit = kFlashScratchOff;

constexpr uint32_t kDirMagic = 0x31524944u; /* "DIR1" */
constexpr uint32_t kEntMagic = 0x31544E45u; /* "ENT1" */
constexpr uint32_t kObjMagic = 0x314A424Fu; /* "OBJ1" */
/* FK_LIBUNIT: a shared library (or the libraries of a cycle) linked for
 * one slot: its code in the extent, its globals at a fixed place of the
 * slot's library window (data_blk/data_bytes: that range), reserved[0]:
 * the slot + 1. An FK_APP linked against such units has the same
 * reserved[0]; 0: any slot. FK_LIBFILE: a library file of the card, as
 * it is (exec links from it). FK_LIBSHARE: a globally shared library
 * (SMMU-aliased fixed-VA data): one code copy and one data template in
 * the extent for every slot, fixed data VA recorded in the header,
 * reserved[0] = 0. */
enum flash_kind_t : uint32_t
{
  FK_APP      = 1u,
  FK_DATA     = 2u,
  FK_LIBUNIT  = 3u,
  FK_LIBFILE  = 4u,
  FK_LIBSHARE = 5u
};

struct flash_dir_ent
{
  uint32_t magic;
  uint32_t state; /* 0xFFFFFFFF: live; 0: dropped (1 -> 0 in place) */
  uint32_t kind;  /* flash_kind_t */
  uint32_t isa;   /* 40 ARM, 243 RISC-V, 0 data */
  uint32_t name_hash;
  uint32_t key_size;
  uint32_t key_crc;
  uint32_t key_build;
  uint32_t extent; /* offset from the flash base */
  uint32_t extent_bytes;
  uint32_t data_blk; /* app area offset of the globals block (apps) */
  uint32_t data_bytes;
  uint32_t generation;
  uint32_t reserved[2];
  uint32_t crc;
};
static_assert (sizeof (flash_dir_ent) == 64u, "a directory entry is 64 bytes");

struct flash_libfile_disk
{
  char     name[FAT32_NAME_MAX];
  uint32_t size;
  uint32_t crc;
};

struct flash_obj_hdr
{
  uint32_t magic;
  uint32_t header_bytes;
  char     name[FAT32_NAME_MAX];
  uint32_t kind;
  uint32_t isa;
  uint32_t file_size;
  uint32_t file_crc;
  uint32_t build_id;
  uint32_t code_off; /* app code, from the extent */
  uint32_t code_bytes;
  uint32_t lib_code_off;
  uint32_t lib_code_bytes;
  uint32_t data_off; /* the initial data image, from the extent */
  uint32_t data_bytes;
  uint32_t data_blk; /* app area offset of the globals block */
  uint32_t data_bytes_mem; /* globals block size, bss included */
  uint32_t entry_off; /* app_entry from the app's code */
  uint32_t app_data_bytes; /* the app's part of the data image */
  uint32_t lib_data_off; /* the libraries' part, in the globals block */
  uint32_t lib_hdr_off;  /* lib_hdr_t, in the globals block */
  uint32_t app_init_off, app_init_count, app_fini_off, app_fini_count;
  uint32_t app_exidx_off, app_exidx_count; /* from the extent */
  uint32_t lib_exidx_off, lib_exidx_count;
  uint32_t unix_sys_off; /* libunix's __unix_sys, in the globals block */
  uint32_t has_unix_sys;
  uint32_t needs_stack, needs_heap, needs_thread_stack;
  uint32_t nlibs;
  struct
  {
    uint32_t init_off, init_count, fini_off, fini_count;
  } libs[kMaxLibs];
  uint32_t nlibfiles;
  flash_libfile_disk libfiles[kMaxLibs];
  /* Shared libraries: FK_APP, the units it is linked against (constructor
   * order); FK_LIBUNIT/FK_LIBSHARE, those it imports from. */
  uint32_t slot; /* + 1: the slot it is linked for; 0: any */
  uint32_t nunits;
  struct
  {
    uint32_t extent, generation;
  } units[kMaxLibs];
  /* FK_LIBUNIT: its globals in the slot's window (the initial image is
   * data_off/data_bytes), its export table ({ hash, address, name
   * offset } x nexports, then the names); libs[]: from the window base.
   * FK_LIBSHARE: data_off/data_bytes hold a page-aligned initial data
   * template in flash, mapped copy-on-write at share_va/share_bytes in
   * every process; libs[] are absolute fixed VAs. */
  uint32_t win_off, win_bytes;
  uint32_t exports_off, nexports, exports_bytes;
  uint32_t share_va, share_bytes;
  uint32_t has_lib_hdr; /* FK_APP: lib_hdr_off is valid in its globals block */
  /* Paged FK_APP (UNIX_CODE_PAGED, native single-module): code_off points
   * at the linked page images in the extent, linked once for code_base;
   * pages [0, rx_pages) stay trap-stubbed and page in on first fetch, pages
   * [rx_pages, span_pages) are fixed RO pages copied resident at start.
   * data_off/data_bytes hold the initial globals image in the extent, and
   * data_blk/data_bytes_mem name the persistent PSRAM Cache Data block it is
   * copied into at start (the block stays reserved by the entry). */
  uint32_t paged;
  uint32_t overlay;        /* 1: overlay image linked for an app's overlay window */
  uint32_t code_base;
  uint32_t rx_pages;
  uint32_t span_pages;     /* linked code pages in this image (main or overlay) */
  uint32_t overlay_pages;  /* main app: trailing pages reserved for overlays */
  uint32_t page_crc_off;   /* per-page CRC32 table, from the extent */
  uint32_t page_crc_count; /* span_pages */
  uint32_t crc;
};
static_assert (sizeof (flash_obj_hdr) <= MU_FLASH_SECTOR,
               "the object header shares the extent's first sector");

static mutex    s_flash_mtx{ "flash" };
/* Serialises overlay linking/remapping with other overlay loads and shell
 * flash-store mutations (extent allocation and directory updates). */
static mutex_recursive s_code_store_mtx{ "code-store" };
/* The sector staging buffer (SRAM: PSRAM and flash are off while it is
 * programmed): a pool block, taken by flash_txn_begin, freed by its end. */
static uint8_t* s_flash_stage;
static mu_flash_op s_flash_ops[1u + MU_FLASH_SECTOR / MU_FLASH_PAGE];
static int      s_dir_copy = -1; /* -1: no valid directory yet */
static uint32_t s_dir_gen;
static bool     s_flash_ready;
static uint32_t g_build_id;
static uint32_t g_cache_hits, g_cache_misses;
static bool     s_cache_disabled; /* too many entries: flash clear first */

static uint32_t crc32_ieee (const uint8_t* data, uint32_t len);
extern "C" void scl_loader_lock (void);
extern "C" void scl_loader_unlock (void);

static uint32_t
fnv1a (uint32_t h, const void* data, uint32_t len)
{
  const uint8_t* p = static_cast<const uint8_t*> (data);
  for (uint32_t i = 0u; i < len; ++i)
    {
      h ^= p[i];
      h *= 16777619u;
    }
  return h;
}

static uint32_t
name_hash_ci (const char* s)
{
  uint32_t h = 2166136261u;
  for (; *s; ++s)
    {
      char c = (*s >= 'A' && *s <= 'Z') ? static_cast<char> (*s - 'A' + 'a') : *s;
      h      = fnv1a (h, &c, 1u);
    }
  return h;
}

static uint32_t
ent_crc (const flash_dir_ent& e)
{
  return crc32_ieee (reinterpret_cast<const uint8_t*> (&e), sizeof (e) - 4u);
}

static bool
ent_valid (const flash_dir_ent& e)
{
  return e.magic == kEntMagic && e.state == 0xFFFFFFFFu && e.crc == ent_crc (e);
}

static uint32_t
obj_crc (const flash_obj_hdr& h)
{
  return crc32_ieee (reinterpret_cast<const uint8_t*> (&h), sizeof (h) - 4u);
}

static const flash_dir_ent*
dir_ent_at (int copy, unsigned idx)
{
  return reinterpret_cast<const flash_dir_ent*> (
      kAppStoreBase + static_cast<uint32_t> (copy) * kFlashDirBytes + idx * 64u);
}

/* The superblock (entry 0) of a directory copy, format 2 (kind == 2):
 * key_size, key_crc, key_build, extent = the CRC32 of each of its 4
 * sectors (sector 0 from byte 64, after the superblock). A copy is valid
 * only if all four match: a power cut that tears page 0 after the
 * superblock but before entries 1-3, or any later sector, leaves the copy
 * invalid, so the other one is used. Format 1 (kind == 0, written before)
 * has no sector CRCs; it is still read, and the next write replaces it. */
constexpr uint32_t kDirFormatCrcs = 2u;

static uint32_t
dir_sector_crc (const uint8_t* sec, unsigned idx)
{
  const uint32_t skip = idx == 0u ? sizeof (flash_dir_ent) : 0u;
  return crc32_ieee (sec + skip, MU_FLASH_SECTOR - skip);
}

static bool
dir_super (int copy, uint32_t* gen)
{
  flash_dir_ent s;
  std::memcpy (&s, dir_ent_at (copy, 0u), sizeof (s));
  if (s.magic != kDirMagic || s.state != 0xFFFFFFFFu || s.crc != ent_crc (s))
    return false;
  if (s.kind == kDirFormatCrcs)
    {
      const uint32_t want[4] = { s.key_size, s.key_crc, s.key_build, s.extent };
      for (unsigned k = 0u; k < 4u; ++k)
        if (dir_sector_crc (reinterpret_cast<const uint8_t*> (
                                kAppStoreBase + static_cast<uint32_t> (copy) * kFlashDirBytes
                                + k * MU_FLASH_SECTOR),
                            k)
            != want[k])
          return false;
    }
  else if (s.kind != 0u)
    return false;
  *gen = s.generation;
  return true;
}

static void
dir_load (void)
{
  uint32_t g0 = 0u, g1 = 0u;
  const bool v0 = dir_super (0, &g0), v1 = dir_super (1, &g1);
  if (!v0 && !v1)
    {
      s_dir_copy = -1;
      s_dir_gen  = 0u;
    }
  else if (v0 && (!v1 || g0 >= g1))
    {
      s_dir_copy = 0;
      s_dir_gen  = g0;
    }
  else
    {
      s_dir_copy = 1;
      s_dir_gen  = g1;
    }
}

/* What Core 1's guest supervisor shows (a stuck guest: a park that
 * timed out, a kill that does not end). */
static void
guest_bridge_dump (const char* why)
{
  volatile rv_bridge_t* b = GUEST_BRIDGE;
  shprintf ("  [guest] %s: alive=0x%08lx halt_req=%lu halted=%lu traps=%lu "
            "fault cause=0x%lx pc=0x%08lx va=0x%08lx insn=0x%08lx "
            "rpc req=%lu ack=%lu op=%lu slot=%lu a0=0x%08lx ret=%ld\n",
            why, static_cast<unsigned long> (b->sup_alive),
            static_cast<unsigned long> (b->sup_halt_req),
            static_cast<unsigned long> (b->sup_halted),
            static_cast<unsigned long> (b->fault_count),
            static_cast<unsigned long> (b->bad_mcause),
            static_cast<unsigned long> (b->bad_mepc),
            static_cast<unsigned long> (b->bad_va),
            static_cast<unsigned long> (b->bad_insn),
            static_cast<unsigned long> (b->rpc_req_seq),
            static_cast<unsigned long> (b->rpc_ack_seq),
            static_cast<unsigned long> (b->rpc_op),
            static_cast<unsigned long> (b->rpc_slot),
            static_cast<unsigned long> (b->rpc_a0),
            static_cast<long> (b->rpc_ret));
  for (unsigned i = 0u; i < RV_MAX_TASKS && i < kMaxProcSlots; ++i)
    if (b->tasks[i].state != RV_TASK_IDLE || b->tasks[i].cmd != 0u)
      shprintf ("  [guest]   task %u: state=%lu cmd=%lu stop_req=%lu exit=%ld\n", i,
                static_cast<unsigned long> (b->tasks[i].state),
                static_cast<unsigned long> (b->tasks[i].cmd),
                static_cast<unsigned long> (b->tasks[i].stop_req),
                static_cast<long> (b->tasks[i].exit_code));
}

/* Park Core 1 away from XIP while the flash is written. */
static bool
flash_park_core1 (void)
{
  if (g_core1_is_guest)
    {
      GUEST_BRIDGE->sup_halted   = 0u;
      GUEST_BRIDGE->sup_halt_req = 1u;
      cpu_mb ();
      for (unsigned ms = 0u; ms < 500u; ++ms)
        {
          if (GUEST_BRIDGE->sup_halted != 0u)
            return true;
          sysclock.sleep_for (1);
        }
      /* The guest did not reach its supervisor loop (a long-running app):
       * do not write flash behind its back; the caller loads the app the
       * usual way instead. */
      guest_bridge_dump ("flash park timed out");
      GUEST_BRIDGE->sup_halt_req = 0u;
      cpu_mb ();
      return false;
    }

  /* Native Core 1: take it out of scheduling and wait until its idle
   * thread runs, then ask it to spin in SRAM with interrupts masked. */
  os::rtos::scheduler::cpu_online (1u, false);
  while (port_cpu_id () != 0u)
    this_thread::yield ();
  port_smp_ipi (1u);
  for (unsigned ms = 0u;
       ms < 40u
       && os::rtos::scheduler::current_thread_[1]
              != os::rtos::scheduler::os_idle_thread_core[1];
       ++ms)
    {
      port_smp_ipi (1u);
      sysclock.sleep_for (1);
    }
  if (os::rtos::scheduler::current_thread_[1]
      != os::rtos::scheduler::os_idle_thread_core[1])
    {
      os::rtos::scheduler::cpu_online (1u, true);
      port_smp_ipi (1u);
      return false;
    }
  tlb_uos_core1_park_request ();
  for (unsigned ms = 0u; ms < 5000u; ++ms)
    {
      if (tlb_uos_core1_park_acked ())
        return true;
      sysclock.sleep_for (1);
    }
  tlb_uos_core1_park_release ();
  os::rtos::scheduler::cpu_online (1u, true);
  port_smp_ipi (1u);
  return false;
}

static void
flash_unpark_core1 (void)
{
  if (g_core1_is_guest)
    {
      GUEST_BRIDGE->sup_halt_req = 0u;
      cpu_mb ();
      for (unsigned ms = 0u; ms < 1000u; ++ms)
        {
          if (GUEST_BRIDGE->sup_halted == 0u)
            break;
          sysclock.sleep_for (1);
        }
      return;
    }
  tlb_uos_core1_park_release ();
  for (unsigned ms = 0u; ms < 1000u; ++ms)
    {
      if (!tlb_uos_core1_park_acked ())
        break;
      sysclock.sleep_for (1);
    }
  os::rtos::scheduler::cpu_online (1u, true);
  port_smp_ipi (1u);
}

/* Freeze times, in µs: the longest XIP-off call (Core 0's interrupts off,
 * nothing runs from flash or PSRAM), and the last and longest time Core 1
 * was parked for one (from the park to the unpark). Core 1 is parked per
 * XIP-off call (at most one sector), not per transaction: between the
 * calls it runs; nothing reads the sectors being written (a new extent or
 * the directory copy not in use) until the transaction's end, which
 * flushes the XIP cache. */
static uint32_t g_xipoff_max_us, g_freeze_last_us, g_freeze_max_us;
/* A park failed inside the transaction: its other operations are skipped
 * (the flash is left as a power cut would leave it), and flash_txn_end()
 * reports the failure. */
static bool s_txn_failed;
static bool flash_park_core1 (void);
static void flash_unpark_core1 (void);

static inline uint32_t
cycles_to_us (uint32_t c)
{
  return static_cast<uint32_t> ((static_cast<uint64_t> (c) * 1000000u) / app_cpu_hz ());
}

/* Power-cut injection (flash pctest): when s_cut_at != 0, the flash
 * operations are counted, and the s_cut_at-th one is cut: a page program
 * writes only its first s_cut_tear bytes (a torn page); an erase leaves
 * some of the sector's old 0 bits (a half-done erase: old data | a mask).
 * Every operation after it is skipped (the power is gone) until the test
 * "reboots" the store. s_cut_old: a 4 KB SRAM buffer for the old sector. */
static uint32_t  s_cut_at, s_cut_count, s_cut_tear;
static bool      s_cut_done;
static uint8_t*  s_cut_old;
static uint8_t   s_cut_page[MU_FLASH_PAGE];

static void
flash_run_cut (const mu_flash_op* ops, uint32_t n)
{
  for (uint32_t i = 0u; i < n; ++i)
    {
      if (s_cut_done)
        return;
      const mu_flash_op& op = ops[i];
      if (++s_cut_count != s_cut_at)
        {
          mu_flash_run (&op, 1u);
          continue;
        }
      s_cut_done = true;
      if (op.data != nullptr)
        {
          for (uint32_t k = 0u; k < MU_FLASH_PAGE; ++k)
            s_cut_page[k] = k < s_cut_tear ? op.data[k] : 0xFFu;
          const mu_flash_op t{ op.offset, MU_FLASH_PAGE, s_cut_page };
          mu_flash_run (&t, 1u);
        }
      else
        {
          /* The old sector (XIP, read before the erase), then erased, then
           * programmed back with some of its 0 bits: old | mask. */
          std::memcpy (s_cut_old,
                       reinterpret_cast<const void*> (MU_FLASH_XIP_BASE + op.offset),
                       MU_FLASH_SECTOR);
          mu_flash_run (&op, 1u);
          for (uint32_t k = 0u; k < MU_FLASH_SECTOR; ++k)
            s_cut_old[k] |= static_cast<uint8_t> (0x5Au + k * 7u + s_cut_tear);
          for (uint32_t pg = 0u; pg < MU_FLASH_SECTOR / MU_FLASH_PAGE; ++pg)
            {
              const mu_flash_op t{ op.offset + pg * MU_FLASH_PAGE, MU_FLASH_PAGE,
                                   s_cut_old + pg * MU_FLASH_PAGE };
              mu_flash_run (&t, 1u);
            }
        }
    }
}

/* One XIP-off call with Core 1 parked around it, timed (Core 1 parked:
 * this runs on Core 0). fn: mu_flash_run or the like. */
template <typename F>
static void
flash_parked (F fn)
{
  if (s_txn_failed)
    return;
  if (!flash_park_core1 ())
    {
      s_txn_failed = true;
      return;
    }
  const uint32_t p0 = app_cycles ();
  fn ();
  const uint32_t p1 = app_cycles ();
  flash_unpark_core1 ();
  const uint32_t us = cycles_to_us (p1 - p0);
  if (us > g_xipoff_max_us)
    g_xipoff_max_us = us;
  g_freeze_last_us = cycles_to_us (app_cycles () - p0);
  if (g_freeze_last_us > g_freeze_max_us)
    g_freeze_max_us = g_freeze_last_us;
}

static void
flash_run (const mu_flash_op* ops, uint32_t n)
{
  flash_parked ([&] {
    if (s_cut_at != 0u)
      flash_run_cut (ops, n);
    else
      mu_flash_run (ops, n);
  });
}

/* One flash transaction: exclude exec and other writers, park Core 1, and
 * hold the swap/page-fault lock. mu_flash_run() may be called any number of
 * times in between (it re-enters XIP after each). */
static bool
flash_txn_begin (void)
{
  if (!s_flash_ready)
    return false;
  s_flash_mtx.lock ();
  s_flash_stage = blk_alloc (pool (), MU_FLASH_SECTOR);
  if (s_flash_stage == nullptr)
    {
      shprintf ("  flash: no pool block for the staging sector\n");
      s_flash_mtx.unlock ();
      return false;
    }
  scl_loader_lock ();
  s_txn_failed = false;
  return true;
}

/* true: every operation of the transaction ran. */
static bool
flash_txn_end (void)
{
  mu_flash_xip_flush ();
  scl_loader_unlock ();
  blk_free (pool (), s_flash_stage);
  s_flash_stage = nullptr;
  const bool ok = !s_txn_failed;
  if (!ok)
    shprintf ("  flash: Core 1 could not be parked: the write was abandoned\n");
  s_txn_failed = false;
  s_flash_mtx.unlock ();
  return ok;
}

/* Erase and program one 4 KB sector from an SRAM buffer. */
static void
flash_sector_write_raw (uint32_t offset, const uint8_t* data, bool page0_last = false)
{
  /* page0_last: the pages in the order 1..15, 0 (a directory copy's
   * superblock is in page 0 and must be the last thing written). */
  constexpr unsigned kPages = MU_FLASH_SECTOR / MU_FLASH_PAGE;
  s_flash_ops[0] = mu_flash_op{ offset, MU_FLASH_SECTOR, nullptr };
  for (unsigned i = 0u; i < kPages; ++i)
    {
      const unsigned pg = page0_last ? (i + 1u) % kPages : i;
      s_flash_ops[1u + i]
          = mu_flash_op{ offset + pg * MU_FLASH_PAGE, MU_FLASH_PAGE,
                         data + pg * MU_FLASH_PAGE };
    }
  flash_run (s_flash_ops, 1u + MU_FLASH_SECTOR / MU_FLASH_PAGE);
}

/* Write len bytes at a 4 KB-aligned flash offset, staging each sector
 * through SRAM (the source may be PSRAM, which is inaccessible with XIP
 * off). */
static void
flash_write_bytes (uint32_t offset, const void* src, uint32_t len)
{
  const uint8_t* p = static_cast<const uint8_t*> (src);
  while (len != 0u)
    {
      const uint32_t sec = offset & ~(MU_FLASH_SECTOR - 1u);
      const uint32_t in  = offset - sec;
      uint32_t       n   = MU_FLASH_SECTOR - in;
      if (n > len)
        n = len;
      std::memset (s_flash_stage, 0xFF, MU_FLASH_SECTOR);
      std::memcpy (s_flash_stage + in, p, n);
      flash_sector_write_raw (sec, s_flash_stage);
      offset += n;
      p += n;
      len -= n;
    }
}

static uint32_t
store_rel (uint32_t offset) /* an app-store offset -> a flash offset */
{
  return kAppStoreBase - kFlashBase + offset;
}

/* A code sink for SCL's streamed split loader: it assembles 4 KB sectors
 * in a caller buffer and writes each complete sector to the new extent in
 * one flash transaction (no sector is rewritten). */
struct flash_code_sink
{
  uint32_t extent;
  uint32_t code_off;
  uint32_t run_base;
  uint32_t flushed;
  uint32_t fill;
  uint8_t* sector;
  bool     failed;
};

static loader::error
flash_code_sink_write (void* ctx, uint32_t run, std::span<const std::byte> bytes) noexcept
{
  flash_code_sink* s = static_cast<flash_code_sink*> (ctx);
  if (s->failed || run < s->run_base)
    {
      s->failed = true;
      return loader::error::BAD_SECTION;
    }
  const uint32_t rel = run - s->run_base;
  if (rel != s->flushed + s->fill)
    {
      s->failed = true;
      return loader::error::BAD_SECTION;
    }
  const uint8_t* p    = reinterpret_cast<const uint8_t*> (bytes.data ());
  uint32_t       left = static_cast<uint32_t> (bytes.size ());
  while (left != 0u)
    {
      uint32_t n = MU_FLASH_SECTOR - s->fill;
      if (n > left)
        n = left;
      std::memcpy (s->sector + s->fill, p, n);
      s->fill += n;
      p += n;
      left -= n;
      if (s->fill == MU_FLASH_SECTOR)
        {
          flash_write_bytes (store_rel (s->extent + s->code_off + s->flushed), s->sector,
                             MU_FLASH_SECTOR);
          if (s_txn_failed)
            {
              s->failed = true;
              return loader::error::OUT_OF_MEMORY;
            }
          s->flushed += MU_FLASH_SECTOR;
          s->fill = 0u;
        }
    }
  return loader::error::OK;
}

static bool
flash_code_sink_finish (flash_code_sink* s)
{
  if (s->failed)
    return false;
  if (s->fill != 0u)
    {
      flash_write_bytes (store_rel (s->extent + s->code_off + s->flushed), s->sector, s->fill);
      if (s_txn_failed)
        {
          s->failed = true;
          return false;
        }
      s->flushed += s->fill;
      s->fill = 0u;
    }
  return true;
}

/* Write a new directory copy with `add` (one entry, or null) and `drop`
 * (indices). The superblock (entry 0, the first page of sector 0) goes
 * last: sectors 1..3 first, then sector 0 with its first page programmed
 * after the others. Until that page is written the new copy has no valid
 * superblock (the erase took the old one), so a power cut leaves the other
 * copy in use. */
static int
dir_commit (const flash_dir_ent* add, unsigned add_idx,
            const unsigned* drop, unsigned ndrop)
{
  const int      dst = (s_dir_copy < 0) ? 0 : 1 - s_dir_copy;
  const uint32_t gen = s_dir_gen + 1u;
  constexpr unsigned kSecs = kFlashDirBytes / MU_FLASH_SECTOR;
  static_assert (kSecs == 4u, "the superblock holds 4 sector CRCs");
  uint32_t secrc[kSecs] = {};
  for (unsigned k = 1u; k <= kSecs; ++k)
    {
      const unsigned sec = k % kSecs; /* 1, 2, 3, then 0 */
      std::memset (s_flash_stage, 0xFF, MU_FLASH_SECTOR);
      if (s_dir_copy >= 0)
        std::memcpy (s_flash_stage,
                     reinterpret_cast<const void*> (kAppStoreBase
                                                   + static_cast<uint32_t> (s_dir_copy)
                                                         * kFlashDirBytes
                                                   + sec * MU_FLASH_SECTOR),
                     MU_FLASH_SECTOR);
      for (unsigned d = 0u; d < ndrop; ++d)
        if (drop[d] / (MU_FLASH_SECTOR / 64u) == sec)
          {
            flash_dir_ent e;
            std::memcpy (&e, s_flash_stage + (drop[d] % (MU_FLASH_SECTOR / 64u)) * 64u,
                         sizeof (e));
            e.state = 0u;
            e.crc   = ent_crc (e);
            std::memcpy (s_flash_stage + (drop[d] % (MU_FLASH_SECTOR / 64u)) * 64u,
                         &e, sizeof (e));
          }
      if (add != nullptr && add_idx / (MU_FLASH_SECTOR / 64u) == sec)
        std::memcpy (s_flash_stage + (add_idx % (MU_FLASH_SECTOR / 64u)) * 64u,
                     add, sizeof (*add));
      secrc[sec] = dir_sector_crc (s_flash_stage, sec);
      if (sec == 0u)
        {
          /* Last: sectors 1-3 are written, their CRCs known. */
          flash_dir_ent s{};
          s.magic      = kDirMagic;
          s.state      = 0xFFFFFFFFu;
          s.kind       = kDirFormatCrcs;
          s.key_size   = secrc[0];
          s.key_crc    = secrc[1];
          s.key_build  = secrc[2];
          s.extent     = secrc[3];
          s.generation = gen;
          s.crc        = ent_crc (s);
          std::memcpy (s_flash_stage, &s, sizeof (s));
        }
      flash_sector_write_raw (store_rel (static_cast<uint32_t> (dst) * kFlashDirBytes
                                         + sec * MU_FLASH_SECTOR),
                              s_flash_stage, sec == 0u);
    }
  if (s_txn_failed)
    return -1; /* the new copy is incomplete: the old one stays in use */
  s_dir_copy = dst;
  s_dir_gen  = gen;
  return 0;
}

/* Add `e` to the directory and drop the entries `drop` (ndrop indices)
 * in the same directory write. */
/* A free directory entry? */
static bool
dir_has_free (void)
{
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent x;
      std::memcpy (&x, dir_ent_at (s_dir_copy < 0 ? 0 : s_dir_copy, i), sizeof (x));
      if (!ent_valid (x))
        return true;
    }
  return false;
}

static int
dir_add (const flash_dir_ent& e, const unsigned* drop = nullptr, unsigned ndrop = 0u,
         unsigned* out_idx = nullptr)
{
  unsigned free_idx = 0u;
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent x;
      std::memcpy (&x, dir_ent_at (s_dir_copy < 0 ? 0 : s_dir_copy, i), sizeof (x));
      if (!ent_valid (x))
        {
          free_idx = i;
          break;
        }
    }
  if (free_idx == 0u)
    return -1;
  if (!flash_txn_begin ())
    return -1;
  int r = dir_commit (&e, free_idx, drop, ndrop);
  flash_txn_end ();
  if (r == 0 && out_idx != nullptr)
    *out_idx = free_idx;
  return r;
}

static int
dir_drop (unsigned idx)
{
  if (s_dir_copy < 0 || idx == 0u || idx >= kFlashDirEntries)
    return -1;
  if (!flash_txn_begin ())
    return -1;
  int r = dir_commit (nullptr, 0u, &idx, 1u);
  flash_txn_end ();
  return r;
}

static bool
obj_read (const flash_dir_ent& e, flash_obj_hdr* h)
{
  if (e.extent < kFlashExtentBase || e.extent + MU_FLASH_SECTOR > kFlashExtentLimit)
    return false;
  std::memcpy (h, reinterpret_cast<const void*> (kAppStoreBase + e.extent),
               sizeof (*h));
  return h->magic == kObjMagic && h->header_bytes == sizeof (*h)
         && h->crc == obj_crc (*h);
}

static bool
extent_running (const flash_dir_ent& e)
{
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active
        && (proc_at (i)->code_overlay_extent == e.extent
            || (proc_at (i)->from_flash && proc_at (i)->flash_extent == e.extent)))
      return true;
  return false;
}

/* A cached app's globals block belongs to its directory entry, from the
 * entry's creation (or its reservation at boot) until the entry is dropped:
 * it stays reserved while the app is not running, so no other entry gets
 * it. s_blk_owned[i]: entry i holds its block (false: never reserved, e.g.
 * an entry whose block overlaps another's; such an entry is not used). */
static bool s_blk_owned[kFlashDirEntries];

/* Entry `idx` (being dropped): free its globals block if it holds one. */
static void
cache_data_block_free (unsigned idx, const flash_dir_ent& e)
{
  if (idx < kFlashDirEntries && s_blk_owned[idx] && e.kind == FK_APP
      && e.data_blk != 0u && e.data_bytes != 0u)
    blk_free (s_cdata, reinterpret_cast<uint8_t*> (
                           static_cast<uintptr_t> (kAppAreaBase + e.data_blk)));
  if (idx < kFlashDirEntries)
    s_blk_owned[idx] = false;
}

/* The cached entries of the app file `filename` that are not running and
 * that a new entry `ne` (for `slot`) replaces: an older file, older
 * libraries, an older OS build, or the same slot. An entry of the same
 * file for another slot stays. Up to `max`; their count. */
static unsigned
cache_same_name (const char* filename, unsigned slot, const flash_dir_ent& ne, unsigned* idx,
                 flash_dir_ent* ents, unsigned max)
{
  unsigned n = 0u;
  if (s_dir_copy < 0)
    return 0u;
  pool_tmp<flash_obj_hdr> ht;
  if (ht.p == nullptr)
    return 0u;
  const uint32_t nh = name_hash_ci (filename);
  for (unsigned i = 1u; i < kFlashDirEntries && n < max; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e) || e.kind != FK_APP || e.name_hash != nh || extent_running (e))
        continue;
      const bool same_key = e.isa == ne.isa && e.key_size == ne.key_size
                            && e.key_crc == ne.key_crc && e.key_build == ne.key_build;
      if (same_key && e.reserved[0] != 0u && e.reserved[0] != slot + 1u)
        continue; /* the same file, for another slot */
      if (!obj_read (e, ht.p) || strcasecmp (ht.p->name, filename) != 0)
        continue;
      idx[n]  = i;
      ents[n] = e;
      n++;
    }
  return n;
}

/* Reserve a cached app's globals block: the directory records it as an
 * offset from the app area's base, the cache-data area starts
 * kCodeAreaBytes into it. */
static uint8_t*
cache_data_take_at (uint32_t app_off, uint32_t len)
{
  if (app_off < kCodeAreaBytes)
    return nullptr;
  return blk_take_at (s_cdata, app_off - kCodeAreaBytes, len);
}

/* Drop the oldest app cache entry that is not running, freeing its
 * globals block. Used when the app area is full of cached entries. */
static bool
cache_evict_one (void)
{
  if (s_dir_copy < 0)
    return false;
  int      victim = -1;
  uint32_t old    = 0xFFFFFFFFu;
  flash_dir_ent e{};
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent x;
      std::memcpy (&x, dir_ent_at (s_dir_copy, i), sizeof (x));
      if (ent_valid (x) && x.kind == FK_APP && !extent_running (x)
          && x.generation < old)
        {
          old    = x.generation;
          victim = static_cast<int> (i);
          e      = x;
        }
    }
  if (victim < 0 || dir_drop (static_cast<unsigned> (victim)) != 0)
    return false;
  cache_data_block_free (static_cast<unsigned> (victim), e);
  return true;
}

static bool unit_evict_one (void);
static bool libfile_evict_one (void);

/* Where new extents must end: kFlashExtentLimit, lowered only by
 * `flash evtest` to fill the store quickly. */
static uint32_t s_extent_limit = kFlashExtentLimit;

/* First fit in the extent area; when full, drop the oldest app cache entry
 * that is not running and retry. Data files are never dropped here. */
static int
extent_alloc (uint32_t bytes, uint32_t* out)
{
  bytes = (bytes + MU_FLASH_SECTOR - 1u) & ~(MU_FLASH_SECTOR - 1u);
  /* Scratch for the interval list (2 KB), in a pool block. */
  struct iv_t
  {
    uint32_t v[kFlashDirEntries][2];
  };
  pool_tmp<iv_t> ivt;
  if (ivt.p == nullptr)
    return -1;
  uint32_t (*iv)[2] = ivt.p->v;
  for (;;)
    {
      unsigned n = 0u;
      for (unsigned i = 1u; i < kFlashDirEntries; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy < 0 ? 0 : s_dir_copy, i),
                       sizeof (e));
          if (ent_valid (e))
            {
              iv[n][0] = e.extent;
              iv[n][1] = e.extent + e.extent_bytes;
              n++;
            }
        }
      /* insertion sort by start */
      for (unsigned i = 1u; i < n; ++i)
        {
          uint32_t a = iv[i][0], b = iv[i][1];
          unsigned j = i;
          while (j > 0u && iv[j - 1u][0] > a)
            {
              iv[j][0] = iv[j - 1u][0];
              iv[j][1] = iv[j - 1u][1];
              --j;
            }
          iv[j][0] = a;
          iv[j][1] = b;
        }
      uint32_t cur = kFlashExtentBase;
      for (unsigned i = 0u; i <= n; ++i)
        {
          uint32_t end = (i < n) ? iv[i][0] : s_extent_limit;
          if (end > s_extent_limit)
            end = s_extent_limit; /* a gap running past the limit */
          if (end > cur && end - cur >= bytes)
            {
              *out = cur;
              return 0;
            }
          if (i < n && iv[i][1] > cur)
            cur = iv[i][1];
        }
      /* Full: evict the oldest app entry that is not running. */
      int      victim = -1;
      uint32_t old    = 0xFFFFFFFFu;
      for (unsigned i = 1u; i < kFlashDirEntries; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy < 0 ? 0 : s_dir_copy, i),
                       sizeof (e));
          if (ent_valid (e) && e.kind == FK_APP && !extent_running (e)
              && e.generation < old)
            {
              old    = e.generation;
              victim = static_cast<int> (i);
            }
        }
      if (victim < 0)
        {
          /* No app to drop: a library file's copy, then a shared library. */
          if (libfile_evict_one () || unit_evict_one ())
            continue;
          return -1;
        }
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, static_cast<unsigned> (victim)),
                   sizeof (e));
      if (dir_drop (static_cast<unsigned> (victim)) != 0)
        return -1;
      cache_data_block_free (static_cast<unsigned> (victim), e);
    }
}

/* The OS build id: a kernel or supervisor change makes cached code stale
 * (its imports point into their export tables). */
static void
build_id_compute (void)
{
  uint32_t h = 2166136261u;
  for (const lib_export_t& e : g_lib_exports)
    {
      h = fnv1a (h, e.name, static_cast<uint32_t> (std::strlen (e.name)) + 1u);
      h = fnv1a (h, &e.addr, sizeof (e.addr));
    }
#if ELF_NATIVE_RT
  for (const app_export_t& e : g_app_exports)
    {
      h = fnv1a (h, e.name, static_cast<uint32_t> (std::strlen (e.name)) + 1u);
      h = fnv1a (h, &e.addr, sizeof (e.addr));
    }
  for (const uos_wrap_t& w : g_uos_wraps)
    {
      h = fnv1a (h, w.name, static_cast<uint32_t> (std::strlen (w.name)) + 1u);
      h = fnv1a (h, &w.fn, sizeof (w.fn));
    }
  for (uint32_t i = 0u; i < g_uos_exports_count; ++i)
    {
      h = fnv1a (h, g_uos_exports[i].name,
                 static_cast<uint32_t> (std::strlen (g_uos_exports[i].name)) + 1u);
      h = fnv1a (h, &g_uos_exports[i].addr, sizeof (g_uos_exports[i].addr));
    }
#endif
  /* Store object-header format version: a firmware whose flash_obj_hdr
   * layout changes must not reuse older app/unit entries. */
  static const char kStoreFmt[] = "dyn-share-objhdr-v5";
  h = fnv1a (h, kStoreFmt, sizeof (kStoreFmt));
  h = fnv1a (h, GUEST_SUP_BIN, sizeof (GUEST_SUP_BIN));
#if !ROOT_RV
  h = fnv1a (h, g_seed_rv_sup_xip_bin, sizeof (g_seed_rv_sup_xip_bin)); /* guests link to it */
#endif
  g_build_id = h;
}

/* Drop directory entries whose object header is unreadable with this
 * firmware's flash_obj_hdr layout (for example entries left by an older
 * build of the OS), or whose kind is unknown. Run once at boot before the
 * cached apps are counted/reserved; a clean store does no flash write. */
static void
store_drop_stale (void)
{
  if (s_dir_copy < 0)
    return;
  struct idx_t
  {
    unsigned v[kFlashDirEntries];
  };
  pool_tmp<idx_t>          it;
  pool_tmp<flash_obj_hdr>  ht;
  if (it.p == nullptr || ht.p == nullptr)
    return;
  unsigned n = 0u;
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e))
        continue;
      const bool known = e.kind == FK_APP || e.kind == FK_DATA || e.kind == FK_LIBUNIT
                         || e.kind == FK_LIBFILE || e.kind == FK_LIBSHARE;
      bool stale = !known || !obj_read (e, ht.p);
      if (!stale && (e.kind == FK_APP || e.kind == FK_LIBUNIT || e.kind == FK_LIBSHARE)
          && e.key_build != g_build_id)
        stale = true;
      if (!stale && e.kind == FK_APP && ht.p->paged != 0u)
        {
          const flash_obj_hdr& h = *ht.p;
          const uint64_t total
              = uint64_t (h.span_pages)
                + (h.overlay != 0u ? 0u : uint64_t (h.overlay_pages));
          if (CODE_ARENA_PAGES == 0u || h.span_pages == 0u
              || h.overlay > 1u
              || (h.overlay != 0u && h.overlay_pages != 0u)
              || h.page_crc_count != h.span_pages
              || h.code_base < CODE_ARENA_BASE
              || h.code_base + total * CODE_VMEM_PAGE_SIZE
                     > uint64_t (CODE_ARENA_BASE)
                            + uint64_t (CODE_ARENA_KB) * 1024u)
            stale = true;
        }
      if (stale)
        it.p->v[n++] = i;
    }
  if (n == 0u)
    return;
  if (!flash_txn_begin ())
    return;
  const int r = dir_commit (nullptr, 0u, it.p->v, n);
  flash_txn_end ();
  if (r == 0)
    aprintf ("Flash: dropped %u stale app-store entr%s (build/layout)\n", n,
             n == 1u ? "y" : "ies");
  else
    aprintf ("Flash: could not drop %u stale app-store entries\n", n);
}

/* At boot: choose the directory copy and reserve the globals block of
 * every cached app, so the app area does not reuse it. */
static void
flash_store_init (bool clean_stale = false)
{
  build_id_compute ();
  dir_load ();
  if (s_dir_copy < 0)
    return;
  if (clean_stale)
    store_drop_stale ();
  if (!app_area_ok ())
    return;
  /* Reserve the globals blocks of the cached apps, but never more than the
   * app area can hold beside the running apps. Above kMaxCachedApps the
   * cache stays off until `flash clear` (or `flash rm`): no boot-time flash
   * writes, and no half-reserved set. */
  unsigned apps = 0u;
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (ent_valid (e) && e.kind == FK_APP)
        apps++;
    }
  if (apps > kMaxCachedApps)
    {
      s_cache_disabled = true;
      return;
    }
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e) || e.kind != FK_APP || e.data_blk == 0u)
        continue;
      pool_tmp<flash_obj_hdr> ht;
      if (ht.p == nullptr)
        break;
      flash_obj_hdr& h = *ht.p;
      if (!obj_read (e, &h) || h.data_bytes_mem == 0u)
        continue;
      const uint32_t len = (h.data_bytes_mem + kAppAreaAlign - 1u)
                           & ~(kAppAreaAlign - 1u);
      s_blk_owned[i] = cache_data_take_at (e.data_blk, len) != nullptr;
    }
}

/* The file's size and CRC, read from the card in pieces (no buffer of
 * its size): the check that a library has not changed. */
static uint32_t crc32_more (uint32_t c, const uint8_t* data, uint32_t len);
static bool
file_key (const char* name, uint32_t* size, uint32_t* crc)
{
  uint32_t c   = 0xFFFFFFFFu;
  uint32_t got = 0u;
  s_fs_mtx.lock ();
  const int r = fat32_read_chunks (
      &g_fs, name,
      [] (const uint8_t* d, uint32_t n, void* x) {
        *static_cast<uint32_t*> (x) = crc32_more (*static_cast<uint32_t*> (x), d, n);
        return 0;
      },
      &c, &got);
  s_fs_mtx.unlock ();
  if (r != 0 || got == 0u)
    return false;
  *size = got;
  *crc  = ~c;
  return true;
}

/* Find a cached app for this file and build id, with all its libraries
 * unchanged. Reserves its globals block on success. */
struct cache_hit_t
{
  flash_dir_ent ent;
  flash_obj_hdr hdr;
  unsigned      idx;
};

static unsigned unit_find_ref (uint32_t extent, uint32_t generation);

/* Whether the library files recorded in `h` (an app's own, or a unit's
 * members) are still the same on the card. */
static bool
libfiles_same (const flash_obj_hdr& h)
{
  for (uint32_t k = 0u; k < h.nlibfiles && k < kMaxLibs; ++k)
    {
      uint32_t sz = 0u, c = 0u;
      if (!file_key (h.libfiles[k].name, &sz, &c) || sz != h.libfiles[k].size
          || c != h.libfiles[k].crc)
        return false;
    }
  return true;
}

/* 1: a hit (*hit filled); 0: a miss (cache it); -1: neither (the cache is
 * off, or this app runs from flash already: load it the usual way). An
 * entry linked against shared libraries is for one slot: it is used there
 * only, and only while those units and their files are the same. */
/* Out of line: called on the shell thread before cache_build; keeping its
 * frame out of proc_spawn matters on the RISC-V 8 KB main stack. */
static int __attribute__ ((noinline))
cache_lookup (unsigned slot, const char* filename, uint32_t flen, uint32_t crc,
              uint16_t machine, cache_hit_t* hit)
{
  if (!s_flash_ready || !app_area_ok () || s_dir_copy < 0 || s_cache_disabled)
    return -1;
  const uint32_t nh = name_hash_ci (filename);
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e) || e.kind != FK_APP || e.isa != machine
          || e.key_size != flen || e.key_crc != crc || e.key_build != g_build_id
          || e.name_hash != nh || (e.reserved[0] != 0u && e.reserved[0] != slot + 1u))
        continue;
      pool_tmp<flash_obj_hdr> ht;
      if (ht.p == nullptr)
        return -1;
      flash_obj_hdr& h = *ht.p;
      if (!obj_read (e, &h) || h.kind != FK_APP || h.paged != 0u
          || h.isa != machine || h.file_size != flen || h.file_crc != crc
          || h.build_id != g_build_id || h.slot != e.reserved[0]
          || strcasecmp (h.name, filename) != 0)
        continue;
      if (!libfiles_same (h))
        continue;
      bool ok = true;
      {
        pool_tmp<flash_obj_hdr> ut;
        if (ut.p == nullptr)
          return -1;
        for (uint32_t k = 0u; k < h.nunits && k < kMaxLibs && ok; ++k)
          {
            const unsigned ui = unit_find_ref (h.units[k].extent, h.units[k].generation);
            flash_dir_ent  ue;
            if (ui != 0u)
              std::memcpy (&ue, dir_ent_at (s_dir_copy, ui), sizeof (ue));
            ok = ui != 0u && obj_read (ue, ut.p) && libfiles_same (*ut.p);
          }
      }
      if (!ok)
        continue;
      if (!s_blk_owned[i])
        continue; /* no globals block of its own: not used */
      if (extent_running (e))
        return -1; /* already running from flash: load it the usual way */
      hit->ent = e;
      hit->hdr = h;
      hit->idx = i;
      g_cache_hits++;
      return 1;
    }
  g_cache_misses++;
  return 0;
}

/* Whether the app file `filename` (on FAT32, of ISA `machine`) has a
 * current entry: the same file, this OS build. Its libraries are not
 * looked at. For the self-test. */
static bool
cache_current (const char* filename, uint16_t machine)
{
  uint32_t sz = 0u, crc = 0u;
  if (!s_flash_ready || s_dir_copy < 0 || s_cache_disabled
      || !file_key (filename, &sz, &crc))
    return false;
  const uint32_t nh = name_hash_ci (filename);
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!(ent_valid (e) && e.kind == FK_APP && e.isa == machine
            && e.key_size == sz && e.key_crc == crc && e.key_build == g_build_id
            && e.name_hash == nh))
        continue;
      pool_tmp<flash_obj_hdr> ht;
      if (ht.p == nullptr || !obj_read (e, ht.p) || ht.p->paged == 0u)
        return true;
    }
  return false;
}

/* The flash chip's JEDEC id (command 0x9F: manufacturer, memory type,
 * capacity) and its size, 2^capacity bytes (0: not a size this code
 * knows, 1 MB to 1 GB). Read at boot. */
static uint8_t  g_flash_jedec[3];
static uint32_t g_flash_bytes;

static void
flash_identify (void)
{
  static uint8_t tx[4] = { 0x9Fu, 0u, 0u, 0u };
  static uint8_t rx[4];
  if (!flash_txn_begin ())
    return;
  flash_parked ([&] { mu_flash_cmd (tx, rx, 4u); });
  if (!flash_txn_end ())
    return;
  std::memcpy (g_flash_jedec, rx + 1, 3u);
  g_flash_bytes = (rx[3] >= 20u && rx[3] <= 30u) ? (1u << rx[3]) : 0u;
}

/* The writer's self-test (step 3): erase, program and read back the scratch
 * sector. Leaves the scratch sector erased. */
static int
flash_selftest (void)
{
  if (!s_flash_ready)
    return -1;
  const uint32_t off = store_rel (kFlashScratchOff);
  uint8_t       page[MU_FLASH_PAGE];
  if (!flash_txn_begin ())
    return -1;
  s_flash_ops[0] = mu_flash_op{ off, MU_FLASH_SECTOR, nullptr };
  flash_run (s_flash_ops, 1u);
  for (unsigned pg = 0u; pg < MU_FLASH_SECTOR / MU_FLASH_PAGE; ++pg)
    {
      for (unsigned i = 0u; i < MU_FLASH_PAGE; ++i)
        page[i] = static_cast<uint8_t> ((pg * MU_FLASH_PAGE + i) * 7u + 3u);
      s_flash_ops[0] = mu_flash_op{ off + pg * MU_FLASH_PAGE, MU_FLASH_PAGE,
                                    page };
      flash_run (s_flash_ops, 1u);
    }
  if (!flash_txn_end ())
    return -1;

  const uint8_t* got
      = reinterpret_cast<const uint8_t*> (kAppStoreBase + kFlashScratchOff);
  int bad = 0;
  for (unsigned i = 0u; i < MU_FLASH_SECTOR; ++i)
    if (got[i] != static_cast<uint8_t> (i * 7u + 3u))
      bad++;
  /* Leave it erased, so the next test starts from the same state. */
  if (!flash_txn_begin ())
    return -1;
  s_flash_ops[0] = mu_flash_op{ off, MU_FLASH_SECTOR, nullptr };
  flash_run (s_flash_ops, 1u);
  if (!flash_txn_end ())
    return -1;
  shprintf ("  flash: scratch sector erase/program/read back: %s (XIP via %s)\n",
            bad == 0 ? "OK" : "FAIL",
            mu_flash_xip_via_stub ? "boot stub" : "enter_cmd_xip");
  return bad == 0 ? 0 : -1;
}

/* What the loader will place (single area, without PSRAM), from the section headers:
 * every SHF_ALLOC section, aligned as SCL aligns it, plus the sorted copy
 * of .ARM.exidx that SCL builds after them. The file sits at the end of
 * its pool block while it loads, so this must stay below it. */
static uint32_t
elf_placed_bytes (const elf_view& f)
{
  const uint32_t shoff = f.rd32 (32u), shentsize = f.rd16 (46u), shnum = f.rd16 (48u);
  uint32_t       used = 0u, exidx = 0u;
  for (uint32_t i = 0u; i < shnum; ++i)
    {
      const uint32_t sh = shoff + i * shentsize;
      if ((f.rd32 (sh + 8u) & 2u) == 0u) /* SHF_ALLOC */
        continue;
      uint32_t al = f.rd32 (sh + 32u);
      al          = al ? al : 4u;
      used        = (used + al - 1u) & ~(al - 1u);
      used += f.rd32 (sh + 20u);
      if (f.rd32 (sh + 4u) == 0x70000001u) /* SHT_ARM_EXIDX */
        exidx += f.rd32 (sh + 20u);
    }
  used = (used + 7u) & ~7u;
  if (exidx)
    used += exidx;
  return used;
}

/* The same for a split load: what goes to the code area (the sections that
 * are not writable, then the sorted .ARM.exidx) and to the data area (the
 * writable ones), aligned as SCL aligns them. */
static void
elf_split_bytes (const elf_view& f, uint32_t* code, uint32_t* data)
{
  const uint32_t shoff = f.rd32 (32u), shentsize = f.rd16 (46u), shnum = f.rd16 (48u);
  uint32_t       c = 0u, d = 0u, exidx = 0u;
  for (uint32_t i = 0u; i < shnum; ++i)
    {
      const uint32_t sh = shoff + i * shentsize, flags = f.rd32 (sh + 8u);
      if ((flags & 2u) == 0u) /* SHF_ALLOC */
        continue;
      uint32_t  al = f.rd32 (sh + 32u);
      al           = al ? al : 4u;
      uint32_t& u  = (flags & 1u) ? d : c; /* SHF_WRITE: data */
      u            = ((u + al - 1u) & ~(al - 1u)) + f.rd32 (sh + 20u);
      if (f.rd32 (sh + 4u) == 0x70000001u) /* SHT_ARM_EXIDX */
        exidx += f.rd32 (sh + 20u);
    }
  c = (c + 7u) & ~7u;
  if (exidx)
    c += exidx;
  *code = c;
  *data = d;
}

/* Paged-code layout of a single-module app: SCL packs all non-writable
 * sections in section order, then appends the sorted .ARM.exidx table at
 * the end. For pageable code we require:
 *   - executable sections come before every fixed (non-exec,
 *     non-writable) section, and
 *   - every fixed section (and the sorted exidx table) starts at or after
 *     the end of the executable pages rounded up to 4 KB.
 * The paged app linker script (app_elf_paged.ld) aligns .rodata to 4 KB and
 * the paged build aligns functions to 4 KB (-falign-functions=4096), so the
 * whole .text range consists of complete page-sized instruction pages. */
#if CODE_ARENA_PAGES > 0
static bool crc32_view (const elf_view& v, uint32_t* out);

struct paged_layout_t
{
  uint32_t code_bytes;
  uint32_t data_bytes;
  uint32_t rx_pages;
  uint32_t span_pages;
  /* One bit per page: 1 = fixed non-executable page (installed resident at
   * start), 0 = RX page (trap-stubbed and paged in on first fetch). */
  uint8_t  fixed_map[kPagedMapBytes];
};

static inline bool
paged_map_get (const paged_layout_t& pl, uint32_t pg)
{
  return (pl.fixed_map[pg >> 3] & (uint8_t) (1u << (pg & 7u))) != 0u;
}

static inline void
paged_map_set (paged_layout_t& pl, uint32_t pg)
{
  pl.fixed_map[pg >> 3] |= (uint8_t) (1u << (pg & 7u));
}

static void
paged_map_range (paged_layout_t& pl, uint32_t base, uint32_t sz)
{
  const uint32_t end = base + sz;
  if (sz == 0u)
    return;
  for (uint32_t pg = base >> TLB_PAGE_SHIFT;
       pg <= ((end - 1u) >> TLB_PAGE_SHIFT); ++pg)
    paged_map_set (pl, pg);
}

/* Page-aware layout of a single-module app. SCL packs the SHF_ALLOC
 * non-writable sections in section-header order and appends the sorted
 * .ARM.exidx table at the 8-byte aligned end. Executable sections may be in
 * any order relative to fixed sections; fixed pages are resident, RX-only
 * pages stay trap-stubbed. A page shared by executable and fixed bytes is
 * kept resident (safe, just not demand-paged). The build still must keep
 * every instruction inside its 4 KB page (page-aligned functions/literal
 * pools; app_elf_paged.ld). */
static int
paged_elf_layout (const elf_view& f, paged_layout_t* out)
{
  if (f.size () < 52u || f.rd8 (0u) != 0x7Fu || f.rd8 (1u) != 'E'
      || f.rd8 (2u) != 'L' || f.rd8 (3u) != 'F')
    return -1;
  const uint32_t shoff = f.rd32 (32u), shentsize = f.rd16 (46u),
                 shnum = f.rd16 (48u);
  if (shentsize < 40u || shoff == 0u || shnum == 0u || shnum > 64u)
    return -1;
  std::memset (out, 0, sizeof *out);
  uint32_t cu = 0u, du = 0u, exidx = 0u;
  bool     have_rx = false;
  for (uint32_t i = 0u; i < shnum; ++i)
    {
      const uint32_t sh    = shoff + i * shentsize;
      const uint32_t type  = f.rd32 (sh + 4u);
      const uint32_t flags = f.rd32 (sh + 8u);
      if ((flags & 2u) == 0u) /* SHF_ALLOC */
        continue;
      uint32_t al = f.rd32 (sh + 32u);
      al          = al ? al : 4u;
      const uint32_t sz = f.rd32 (sh + 20u);
      if (flags & 1u) /* SHF_WRITE: data area */
        {
          du = ((du + al - 1u) & ~(al - 1u)) + sz;
          continue;
        }
      cu = (cu + al - 1u) & ~(al - 1u);
      const uint32_t base = cu;
      if ((flags & 4u) != 0u) /* SHF_EXECINSTR */
        {
          have_rx = true;
        }
      else
        {
          paged_map_range (*out, base, sz);
          if (type == 0x70000001u) /* SHT_ARM_EXIDX */
            exidx += sz / 8u;
        }
      cu = base + sz;
    }
  if (!have_rx)
    return -1;
  const uint32_t exoff = (cu + 7u) & ~7u;
  const uint32_t code_bytes = exoff + exidx * 8u;
  const uint32_t span_bytes = (code_bytes + TLB_PAGE_MASK) & ~TLB_PAGE_MASK;
  if (span_bytes == 0u || (span_bytes >> TLB_PAGE_SHIFT) > CODE_ARENA_PAGES)
    return -1;
  /* Appended sorted exidx table is fixed data too. */
  if (exidx != 0u)
    paged_map_range (*out, exoff, exidx * 8u);
  out->code_bytes = code_bytes;
  out->data_bytes = du;
  out->span_pages = span_bytes >> TLB_PAGE_SHIFT;
  uint32_t rx_count = 0u;
  for (uint32_t pg = 0u; pg < out->span_pages; ++pg)
    if (!paged_map_get (*out, pg))
      rx_count++;
  out->rx_pages = rx_count;
  return 0;
}
#endif /* CODE_ARENA_PAGES > 0 */

/* What an app needs from the SRAM pool: its UNIX_APP_NEEDS record (the
 * section .unix_needs of its file), a field left 0 taking the default of
 * os_config.json; each rounded up to the pool's 32 bytes, a stack capped at
 * 64 KB. Both ISAs get a heap (the OS's runtime, rv_sup's or arm_sup's). */
struct app_needs_t
{
  uint32_t stack, heap, thread_stack;
  uint32_t overlay_pages; /* UNIX_CODE_PAGED main: reserved overlay window */
  bool     declared;      /* the file has a valid record */
  bool     code_in_sram;  /* UNIX_CODE_IN_SRAM */
  bool     code_paged;    /* UNIX_CODE_PAGED */
  bool     code_overlay;  /* UNIX_CODE_OVERLAY */
};

static app_needs_t
elf_needs (const elf_view& f)
{
  app_needs_t n{ DEFAULT_STACK_KB * 1024u, DEFAULT_HEAP_KB * 1024u, THREAD_STACK_KB * 1024u,
                 0u, false, false, false, false };
  const uint32_t shoff = f.rd32 (32u), shentsize = f.rd16 (46u), shnum = f.rd16 (48u),
                 shstrndx = f.rd16 (50u);
  const uint32_t strtab = (shstrndx < shnum) ? f.rd32 (shoff + shstrndx * shentsize + 16u) : 0u;
  static const char kName[] = ".unix_needs";
  const size_t      klen    = sizeof kName;
  for (uint32_t i = 0u; strtab != 0u && i < shnum; ++i)
    {
      const uint32_t sh = shoff + i * shentsize;
      const uint32_t no = strtab + f.rd32 (sh);
      char           nb[sizeof kName];
      if (no + klen > f.size () || !f.read (no, nb, static_cast<uint32_t> (klen))
          || std::memcmp (nb, kName, klen) != 0)
        continue;
      const uint32_t off = f.rd32 (sh + 16u), sz = f.rd32 (sh + 20u);
      unix_needs_t   r{};
      /* Version 1 (24 bytes) has no overlay_pages field; version 2 is the
       * complete struct (28 bytes) and must provide the field. */
      const uint32_t need = 6u * 4u;
      if (sz < need || off > f.size () || sz > f.size () - off)
        break;
      const uint32_t copy = (sz < sizeof r) ? sz : static_cast<uint32_t> (sizeof r);
      if (!f.read (off, &r, copy))
        break;
      if (r.magic != UNIX_NEEDS_MAGIC
          || (r.version != 1u && r.version != UNIX_NEEDS_VERSION))
        break;
      if (r.version < 2u)
        r.overlay_pages = 0u;
      else if (sz < sizeof r)
        break;
      n.declared = true;
      if (r.stack)
        n.stack = r.stack;
      if (r.heap)
        n.heap = r.heap;
      if (r.thread_stack)
        n.thread_stack = r.thread_stack;
      n.overlay_pages = r.overlay_pages;
      n.code_in_sram = (r.flags & UNIX_CODE_IN_SRAM) != 0u;
      n.code_paged   = (r.flags & UNIX_CODE_PAGED) != 0u;
      n.code_overlay = (r.flags & UNIX_CODE_OVERLAY) != 0u;
      break;
    }
  auto round = [] (uint32_t v) { return (v + kPoolAlign - 1u) & ~(kPoolAlign - 1u); };
  n.stack        = round (n.stack < kStackMax ? n.stack : kStackMax);
  n.thread_stack = round (n.thread_stack < kStackMax ? n.thread_stack : kStackMax);
  n.heap         = round (n.heap < kPoolBytes ? n.heap : kPoolBytes);
  return n;
}

/* What app_link gives: run addresses. */
struct app_link_out_t
{
  uint32_t code_run, code_used;
  uint32_t data_run, data_used;
  uint32_t entry_off; /* app_entry, from code_run */
  uint32_t init_base, init_count, fini_base, fini_count;
  uint32_t exidx_base, exidx_count; /* the sorted .ARM.exidx table (0: none) */
  uint32_t unix_sys;                /* the app's __unix_sys (0: none) */
  unsigned nrt;                     /* its libraries' arrays, constructor order */
  struct
  {
    uint32_t init_base, init_count, fini_base, fini_count;
  } rt[kMaxLibs];
};

/* Link the app with the libraries that import from it (s->napp of them;
 * s null or none: the app alone), as one group: their code to code_buf
 * (code_cap bytes, run at code_run, 0: in place), their globals to
 * data_buf (run at data_run, 0: in place). An import goes to `link` first
 * (the OS, the shared libraries), then to the group, the app last. In
 * place, the unwind table is registered for the code (keyed by code_run).
 * -1: an error, printed. */
static int
app_link (const char* filename, const uint8_t* file, uint32_t flen, lib_scan_t* s,
          uint8_t* code_buf, uint32_t code_cap, uint32_t code_run, uint8_t* data_buf,
          uint32_t data_cap, uint32_t data_run, const lib_link_t& link, app_link_out_t* out)
{
  std::memset (out, 0, sizeof (*out));
  const std::span<const std::byte> img (reinterpret_cast<const std::byte*> (file), flen);
  const reloc::area code{ std::span<std::byte> (reinterpret_cast<std::byte*> (code_buf), code_cap),
                          code_run };
  const reloc::area data{ std::span<std::byte> (reinterpret_cast<std::byte*> (data_buf), data_cap),
                          data_run };
  const loader::symbol_source src{ link_resolve, const_cast<lib_link_t*> (&link) };
  const reloc::module*        m = nullptr;
  loader::result<reloc::module> one{ loader::unexpected (loader::error::OK) };
  const unsigned               napp = s ? s->napp : 0u;
  if (napp == 0u)
    {
      one = reloc::load_split_no_init (img, code, data, src);
      if (!one)
        {
          shprintf ("exec: '%s': %s\n", filename, scl_error_name (one.err ()));
          return -1;
        }
      m               = &*one;
      out->exidx_base = m->exidx_base;
      out->exidx_count = m->exidx_count;
    }
  else
    {
      static std::span<const std::byte> imgs[kMaxLibs];
      uint8_t                           mod_of[kMaxLibs];
      unsigned                          k     = 0u;
      uint32_t                          exidx = elf_exidx_bytes (elf_view (file, flen));
      for (unsigned q = 0u; q < s->n; ++q)
        if (!s->shared[q])
          {
            mod_of[q] = static_cast<uint8_t> (k);
            imgs[k++] = std::span<const std::byte> (reinterpret_cast<const std::byte*> (s->f[q]),
                                                    s->size[q]);
            exidx += elf_exidx_bytes (elf_view (s->f[q], s->size[q]));
          }
      imgs[k++]              = img; /* the app last */
      reloc::module_set&  gs = *s->set[1];
      const loader::error e  = reloc::load_split_set_no_init (
          std::span<const std::span<const std::byte>> (imgs, k), code, data, src, gs, true);
      if (e != loader::error::OK)
        {
          shprintf ("exec: '%s' with its libraries:", filename);
          for (unsigned q = 0u; q < s->n; ++q)
            if (!s->shared[q])
              shprintf (" %s", s->name[q]);
          shprintf (": %s\n", scl_error_name (e));
          return -1;
        }
      m = &gs.mods[k - 1u];
      if (exidx != 0u)
        {
          out->exidx_base  = m->code_run + m->used - exidx;
          out->exidx_count = exidx / 8u;
        }
      bool in[kMaxLibs];
      for (unsigned q = 0u; q < s->n; ++q)
        in[q] = !s->shared[q];
      uint8_t        ctor[kMaxLibs];
      const unsigned nc = lib_ctor_order (*s, in, ctor);
      for (unsigned c = 0u; c < nc; ++c)
        {
          uint32_t ib, ic, fb, fc;
          if (!module_rt (gs.mods[mod_of[ctor[c]]], &ib, &ic, &fb, &fc))
            {
              shprintf ("exec: '%s': more than one .init_array/.fini_array section\n",
                        s->name[ctor[c]]);
              return -1;
            }
          out->rt[c] = { ib, ic, fb, fc };
        }
      out->nrt = nc;
    }
  out->code_run  = m->code_run;
  out->code_used = m->used;
  out->data_run  = m->data_run;
  out->data_used = m->data_used;
  const uint32_t entry = reloc::sym (*m, "app_entry");
  if (entry == 0u)
    {
      shprintf ("exec: '%s': no app_entry symbol (extern \"C\" int app_entry (const unix_api_t*, uint32_t))\n",
                filename);
      if (code_run == 0u)
        dl_exidx_unregister (m->code_run);
      return -1;
    }
  out->entry_off = (entry & ~1u) - m->code_run;
  if (!module_rt (*m, &out->init_base, &out->init_count, &out->fini_base, &out->fini_count))
    {
      shprintf ("exec: '%s': more than one .init_array/.fini_array section\n", filename);
      if (code_run == 0u)
        dl_exidx_unregister (m->code_run);
      return -1;
    }
  out->unix_sys = reloc::sym (*m, "__unix_sys");
  return 0;
}

/* Load the .ELF app `file` (flen bytes) into [place, place + place_sz) of
 * its pool block, or, when `code_blk` is given (code_sz bytes in the PSRAM
 * app area), its code there (with the libraries that import from it, of
 * `libs`) and its globals at `place`. The heap is from what was placed to
 * `heap_hi`. Fills the slot's ELF fields, and appends its libraries'
 * arrays to `hdr`; *entry_off = offset of app_entry from the code.
 * `guest`: an app of the other ISA, run on Core 1 (its supervisor runs
 * the constructors); `sys`: the table libunix's __unix_sys gets. */
/* Out of line: proc_spawn's cache path runs with the 8 KB RISC-V main/shell
 * stack; inlining the fallback loader there pushed the streamed link over it. */
static int __attribute__ ((noinline))
elf_load (proc_slot_t* p, const char* filename, const uint8_t* file, uint32_t flen,
          uint32_t* entry_off, const unix_api_t* sys, bool guest, uint8_t* code_blk,
          uint32_t code_sz, const lib_link_t& link, lib_scan_t* libs, lib_hdr_t* hdr,
          uint8_t* place, uint32_t place_sz, uint8_t* heap_hi)
{
  uint32_t entry = 0u, base = 0u, placed = 0u, us = 0u;
  if (code_blk != nullptr)
    {
      app_link_out_t a;
      if (app_link (filename, file, flen, libs, code_blk, code_sz, 0u, place, place_sz, 0u, link,
                    &a)
          != 0)
        return -1;
      base          = a.code_run;
      entry         = base + a.entry_off;
      placed        = a.data_used;
      us            = a.unix_sys;
      p->init_base  = a.init_base;
      p->init_count = a.init_count;
      p->fini_base  = a.fini_base;
      p->fini_count = a.fini_count;
      for (unsigned c = 0u; c < a.nrt && hdr != nullptr && hdr->nlibs < kMaxLibs; ++c)
        hdr->rt[hdr->nlibs++] = { a.rt[c].init_base, a.rt[c].init_count, a.rt[c].fini_base,
                                  a.rt[c].fini_count };
    }
  else
    {
      /* Everything in the pool block (no PSRAM, or UNIX_CODE_IN_SRAM): no
       * libraries. */
      const std::span<const std::byte> img (reinterpret_cast<const std::byte*> (file), flen);
      const std::span<std::byte> slot (reinterpret_cast<std::byte*> (place), place_sz);
      auto r = reloc::load_no_init (img, slot, loader::symbol_source{ link_resolve,
                                                                      const_cast<lib_link_t*> (&link) });
      if (!r)
        {
          shprintf ("exec: '%s': %s\n", filename, scl_error_name (r.err ()));
          return -1;
        }
      const reloc::module& m = *r;
      entry                  = reloc::sym (m, "app_entry");
      base                   = m.code_run;
      placed                 = m.used;
      if (entry == 0u)
        {
          shprintf ("exec: '%s': no app_entry symbol (extern \"C\" int app_entry (const unix_api_t*, uint32_t))\n",
                    filename);
          dl_exidx_unregister (base);
          return -1;
        }
      if (!module_rt (m, &p->init_base, &p->init_count, &p->fini_base, &p->fini_count))
        {
          shprintf ("exec: '%s': more than one .init_array/.fini_array section\n", filename);
          dl_exidx_unregister (base);
          return -1;
        }
      us = reloc::sym (m, "__unix_sys");
    }
  uint8_t* const heap_lo = place + placed;
  p->code_base           = base;
  /* libunix's __unix_sys: set before the constructors run (crt0 sets it
   * again at app_entry), so a constructor may already call printf. */
  if (us && sys)
    *reinterpret_cast<const unix_api_t**> (us) = sys;
  if (!guest)
    app_heap_init (p, heap_lo, heap_hi);
  else
    {
      /* A guest: libunix's __unix_sys is its supervisor's table; its heap
       * follows its globals, run by the supervisor (Core 1). */
      if (us)
        *reinterpret_cast<uint32_t*> (us) = guest_sup_word (GUEST_SUP_API_PTR);
      p->heap_lo = heap_lo;
      p->heap_hi = heap_hi > heap_lo ? heap_hi : heap_lo;
    }
  *entry_off = (entry & ~1u) - base;
  return 0;
}

/* -------------------------------------------------------------------------
 * The code cache (steps 4 and 5). A cache miss links the app for its
 * flash address (code) and a fixed PSRAM globals block (data), writes it
 * to an app-store extent, and runs from flash; its shared libraries are
 * units of the store, linked once per slot (their code in flash, their
 * globals at a fixed place of the slot's library window). A hit copies
 * the initial globals from the extents and starts it.
 * ------------------------------------------------------------------------- */

extern const unix_api_t g_unix_api;

static void
cache_set_unix_sys (uint8_t* data_blk, uint32_t off, bool has, bool guest)
{
  if (!has)
    return;
  if (guest)
    {
      *reinterpret_cast<uint32_t*> (data_blk + off) = guest_sup_word (GUEST_SUP_API_PTR);
      return;
    }
  *reinterpret_cast<const unix_api_t**> (data_blk + off) = &g_unix_api;
}

static void
cache_register_exidx (uint32_t code_run, uint32_t code_used, uint32_t extent,
                       uint32_t exidx_off, uint32_t exidx_count)
{
  if (exidx_count != 0u)
    dl_exidx_register (code_run, code_used, kAppStoreBase + extent + exidx_off,
                       static_cast<int> (exidx_count));
}

/* SCL's unwind registry keeps one entry per code base; a globally shared
 * library's code is registered once while at least one native process uses
 * it (refcounted here), not once per process. */
struct share_exidx_reg_t
{
  uint32_t code, code_bytes, tab, count, refs;
  bool     used;
};
static share_exidx_reg_t s_share_exidx[2u * kMaxLibs];

static bool
share_exidx_ref (uint32_t code, uint32_t code_bytes, uint32_t tab, uint32_t count)
{
  for (unsigned i = 0u; i < 2u * kMaxLibs; ++i)
    if (s_share_exidx[i].used && s_share_exidx[i].code == code)
      {
        s_share_exidx[i].refs++;
        return true;
      }
  for (unsigned i = 0u; i < 2u * kMaxLibs; ++i)
    if (!s_share_exidx[i].used)
      {
        s_share_exidx[i] = { code, code_bytes, tab, count, 1u, true };
        dl_exidx_register (code, code_bytes, tab, static_cast<int> (count));
        return true;
      }
  return false;
}

static void
share_exidx_unref (uint32_t code)
{
  for (unsigned i = 0u; i < 2u * kMaxLibs; ++i)
    if (s_share_exidx[i].used && s_share_exidx[i].code == code)
      {
        if (--s_share_exidx[i].refs == 0u)
          {
            dl_exidx_unregister (code);
            s_share_exidx[i].used = false;
          }
        return;
      }
}

/* Read the live header of a fixed-VA shared unit ref. */
static bool
share_ref_header (const proc_slot_t::proc_share_t& r, flash_dir_ent* e, flash_obj_hdr* h)
{
  const unsigned ui = unit_find_ref (r.extent, r.generation);
  if (ui == 0u)
    return false;
  std::memcpy (e, dir_ent_at (s_dir_copy, ui), sizeof (*e));
  return e->kind == FK_LIBSHARE && obj_read (*e, h) && h->kind == FK_LIBSHARE;
}

/* Release a process's fixed-VA library refs (exidx registry refs; its VMA/
 * frames/PTEs go with tlb_space_destroy). */
static void
share_unref_all (proc_slot_t* p)
{
  if (!p->is_guest)
    for (unsigned i = 0u; i < p->nshares && i < kMaxLibs; ++i)
      {
        flash_dir_ent  e;
        pool_tmp<flash_obj_hdr> ht;
        if (ht.p != nullptr && share_ref_header (p->shares[i], &e, ht.p)
            && ht.p->lib_exidx_count != 0u)
          share_exidx_unref (kAppStoreBase + e.extent + ht.p->code_off);
      }
  p->nshares = 0u;
}

/* Map the fixed data VAs of the process's SMMU-aliased shared libraries
 * (FK_LIBSHARE) into its fresh tlb_space_t, plus the fixed __unix_sys word
 * page, and patch that word with the API table for this process. Called
 * once after tlb_space_init, before the process/guest starts. */
static bool
share_map_process (proc_slot_t* p, bool guest)
{
  if (p->nshares == 0u)
    return true;
  pool_tmp<flash_obj_hdr> ht;
  if (ht.p == nullptr)
    return false;
  for (unsigned i = 0u; i < p->nshares && i < kMaxLibs; ++i)
    {
      flash_dir_ent e;
      if (!share_ref_header (p->shares[i], &e, ht.p))
        return false;
      const flash_obj_hdr& h = *ht.p;
      void* r = tlb_mmap_in (&p->space,
                             reinterpret_cast<void*> (static_cast<uintptr_t> (h.share_va)),
                             h.share_bytes, TLB_PROT_RW,
                             TLB_MAP_FIXED | TLB_MAP_PRIVATE | TLB_MAP_DIRECT | TLB_MAP_LIB,
                             reinterpret_cast<const void*> (
                                 static_cast<uintptr_t> (kAppStoreBase + e.extent + h.data_off)),
                             0u);
      if (r == TLB_MAP_FAILED)
        {
          shprintf ("exec: '%s': mapping shared library data at 0x%08lx failed\n", p->name,
                    static_cast<unsigned long> (h.share_va));
          return false;
        }
    }
  if (tlb_mmap_in (&p->space, reinterpret_cast<void*> (static_cast<uintptr_t> (kShareSysVa)),
                   TLB_PAGE_SIZE, TLB_PROT_RW,
                   TLB_MAP_FIXED | TLB_MAP_PRIVATE | TLB_MAP_ANON | TLB_MAP_LIB, nullptr, 0u)
      == TLB_MAP_FAILED)
    {
      shprintf ("exec: '%s': mapping the shared __unix_sys page failed\n", p->name);
      return false;
    }
  const uint32_t sys = guest ? guest_sup_word (GUEST_SUP_API_PTR)
                             : static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&g_unix_api));
  if (tlb_write (&p->space, kShareSysVa, &sys, 4u) != TLB_OK)
    {
      shprintf ("exec: '%s': writing the shared __unix_sys word failed\n", p->name);
      return false;
    }
  return true;
}

char g_cache_debug[160];
static void
cache_note (const char* what)
{
  std::snprintf (g_cache_debug, sizeof g_cache_debug, "%s", what);
}

/* ---- shared library units ---- */

/* The store entries an exec is using (library files, units): never
 * evicted while it links. lib_scan starts the list. */
static uint32_t  s_pin0[2u * kMaxLibs]; /* outside lib_scan's */
static uint32_t* s_pin     = s_pin0;
static unsigned  s_pin_cap = 2u * kMaxLibs;
static unsigned  s_npin;

static bool
unit_pinned (uint32_t extent)
{
  for (unsigned i = 0u; i < s_npin; ++i)
    if (s_pin[i] == extent)
      return true;
  return false;
}

/* An entry bound to a slot (a unit, or an app linked against units) whose
 * slot runs a process: in use. */
static bool
slot_busy (const flash_dir_ent& e)
{
  const uint32_t s = e.reserved[0];
  return s != 0u && s <= kMaxProcSlots && proc_at (s - 1u)->active;
}

/* An SMMU-aliased globally shared unit (FK_LIBSHARE) with this extent is
 * mapped in a live process: in use. */
static bool
share_busy (uint32_t extent)
{
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    for (unsigned j = 0u; j < proc_at (i)->nshares; ++j)
      if (proc_at (i)->shares[j].extent == extent)
        return true;
  return false;
}

/* The live unit entry (per-slot FK_LIBUNIT or global FK_LIBSHARE) with this
 * extent and generation: its index, else 0. */
static unsigned
unit_find_ref (uint32_t extent, uint32_t generation)
{
  if (s_dir_copy < 0)
    return 0u;
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (ent_valid (e) && (e.kind == FK_LIBUNIT || e.kind == FK_LIBSHARE)
          && e.extent == extent && e.generation == generation)
        return i;
    }
  return 0u;
}

static void
unit_ref_fill (const flash_dir_ent& e, const flash_obj_hdr& h, unit_ref_t* r)
{
  r->extent     = e.extent;
  r->generation = e.generation;
  r->exp        = kAppStoreBase + e.extent + h.exports_off;
  r->nexp       = h.nexports;
  r->share      = (e.kind == FK_LIBSHARE);
  r->share_va   = r->share ? h.share_va : 0u;
  r->share_bytes = r->share ? h.share_bytes : 0u;
}

/* A free page-aligned range in the fixed shared-library data window
 * (kShareVaBase..kShareVaEnd), avoiding every live FK_LIBSHARE unit. */
static bool
share_va_alloc (uint32_t bytes, uint32_t* va_out)
{
  if (bytes == 0u || (bytes & TLB_PAGE_MASK) != 0u)
    return false;
  uint32_t cur = kShareVaBase;
  pool_tmp<flash_obj_hdr> ht;
  if (ht.p == nullptr)
    return false;
  for (bool moved = true; moved && s_dir_copy >= 0;)
    {
      moved = false;
      for (unsigned i = 1u; i < kFlashDirEntries; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
          if (!ent_valid (e) || e.kind != FK_LIBSHARE || !obj_read (e, ht.p))
            continue;
          const flash_obj_hdr& h = *ht.p;
          if (h.share_bytes == 0u)
            continue;
          if (cur < h.share_va + h.share_bytes && h.share_va < cur + bytes)
            {
              cur   = (h.share_va + h.share_bytes + TLB_PAGE_MASK) & ~TLB_PAGE_MASK;
              moved = true;
            }
        }
    }
  if (cur + bytes > kShareVaEnd || cur + bytes < cur)
    return false;
  *va_out = cur;
  return true;
}

/* Drop entry `idx` and every entry linked against it (units that import
 * from it, apps that use it), through others too, in one directory write.
 * false: one of them is in use, or the write failed (nothing dropped). */
static bool
store_drop_cascade (unsigned idx)
{
  struct dl_t
  {
    unsigned      v[kFlashDirEntries];
    uint32_t      ext[kFlashDirEntries], gen[kFlashDirEntries];
    flash_obj_hdr h;
  };
  pool_tmp<dl_t> dt;
  if (dt.p == nullptr || s_dir_copy < 0)
    return false;
  dl_t&    d = *dt.p;
  unsigned n = 0u;
  {
    flash_dir_ent e;
    std::memcpy (&e, dir_ent_at (s_dir_copy, idx), sizeof (e));
    if (!ent_valid (e))
      return false;
    d.v[n]   = idx;
    d.ext[n] = e.extent;
    d.gen[n] = e.generation;
    n++;
  }
  for (bool more = true; more;)
    {
      more = false;
      for (unsigned i = 1u; i < kFlashDirEntries; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
          if (!ent_valid (e)
              || (e.kind != FK_APP && e.kind != FK_LIBUNIT && e.kind != FK_LIBSHARE))
            continue;
          bool have = false;
          for (unsigned k = 0u; k < n && !have; ++k)
            have = d.v[k] == i;
          if (have || !obj_read (e, &d.h))
            continue;
          bool hit = false;
          for (unsigned u = 0u; u < d.h.nunits && u < kMaxLibs && !hit; ++u)
            for (unsigned k = 0u; k < n && !hit; ++k)
              hit = d.h.units[u].extent == d.ext[k] && d.h.units[u].generation == d.gen[k];
          if (hit)
            {
              d.v[n]   = i;
              d.ext[n] = e.extent;
              d.gen[n] = e.generation;
              n++;
              more = true;
            }
        }
    }
  for (unsigned k = 0u; k < n; ++k)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, d.v[k]), sizeof (e));
      if (slot_busy (e) || extent_running (e)
          || ((e.kind == FK_LIBUNIT || e.kind == FK_LIBSHARE)
              && (unit_pinned (e.extent)
                  || (e.kind == FK_LIBSHARE && share_busy (e.extent)))))
        return false;
    }
  /* The app entries' globals blocks are freed after the write. */
  flash_dir_ent* gone = reinterpret_cast<flash_dir_ent*> (&d.h); /* scratch: fits? */
  static_assert (sizeof (flash_obj_hdr) >= 16u * sizeof (flash_dir_ent),
                 "store_drop_cascade keeps up to 16 app entries in the header buffer");
  unsigned ngone = 0u;
  for (unsigned k = 0u; k < n && ngone < 16u; ++k)
    {
      std::memcpy (&gone[ngone], dir_ent_at (s_dir_copy, d.v[k]), sizeof (flash_dir_ent));
      if (gone[ngone].kind == FK_APP)
        {
          d.ext[ngone] = d.v[k]; /* its index */
          ngone++;
        }
    }
  if (!flash_txn_begin ())
    return false;
  const int r = dir_commit (nullptr, 0u, d.v, n);
  if (!flash_txn_end () || r != 0)
    return false;
  for (unsigned k = 0u; k < ngone; ++k)
    cache_data_block_free (d.ext[k], gone[k]);
  /* App entries past the 16 kept: their blocks are freed by index. */
  for (unsigned k = 0u; k < n; ++k)
    if (s_blk_owned[d.v[k]])
      {
        bool done = false;
        for (unsigned j = 0u; j < ngone && !done; ++j)
          done = d.ext[j] == d.v[k];
        if (!done)
          s_blk_owned[d.v[k]] = false; /* its block leaks until reboot: rare */
      }
  return true;
}

/* Drop the oldest unit that is not in use (with what is linked against
 * it): for a full store. */
static bool
unit_evict_one (void)
{
  if (s_dir_copy < 0)
    return false;
  for (;;)
    {
      int      victim = -1;
      uint32_t old    = 0xFFFFFFFFu;
      for (unsigned i = 1u; i < kFlashDirEntries; ++i)
        {
          flash_dir_ent x;
          std::memcpy (&x, dir_ent_at (s_dir_copy, i), sizeof (x));
          if (ent_valid (x) && (x.kind == FK_LIBUNIT || x.kind == FK_LIBSHARE)
              && !slot_busy (x) && !unit_pinned (x.extent)
              && !(x.kind == FK_LIBSHARE && share_busy (x.extent))
              && x.generation < old)
            {
              old    = x.generation;
              victim = static_cast<int> (i);
            }
        }
      if (victim < 0)
        return false;
      if (store_drop_cascade (static_cast<unsigned> (victim)))
        return true;
      return false;
    }
}

/* ---- library files in the store (FK_LIBFILE) ----
 * A .lib file of the card, copied as it is into an extent the first time
 * an exec looks at it (read from the card in pieces): exec links from
 * that copy (XIP), so a library needs no RAM but its linked code. Key:
 * name, size and CRC, any OS build (the file does not depend on it). A
 * changed file gets a new copy; the old one goes in the same write. */

static bool
libfile_store_ok (void)
{
  return s_flash_ready && app_area_ok () && s_dir_copy >= 0 && !s_cache_disabled;
}

static bool
libfile_evict_one (void)
{
  if (s_dir_copy < 0)
    return false;
  int      victim = -1;
  uint32_t old    = 0xFFFFFFFFu;
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent x;
      std::memcpy (&x, dir_ent_at (s_dir_copy, i), sizeof (x));
      if (ent_valid (x) && x.kind == FK_LIBFILE && !unit_pinned (x.extent) && x.generation < old)
        {
          old    = x.generation;
          victim = static_cast<int> (i);
        }
    }
  return victim >= 0 && dir_drop (static_cast<unsigned> (victim)) == 0;
}

static void
pins_clear (void)
{
  s_npin    = 0u;
  s_pin     = s_pin0;
  s_pin_cap = 2u * kMaxLibs;
}

/* lib_scan: a table for every library file and unit of this exec. */
static void
pins_use (uint32_t* at, unsigned cap)
{
  s_npin    = 0u;
  s_pin     = at;
  s_pin_cap = cap;
}

static void
pin_extent (uint32_t extent)
{
  if (!unit_pinned (extent) && s_npin < s_pin_cap)
    s_pin[s_npin++] = extent;
}

/* The flash copy of the library file `name` (size bytes on the card):
 * found, or copied now; it stays pinned for this exec. null: no copy
 * (store full, or a read or write failed: printed). */
static const uint8_t*
libfile_get (const char* name, uint32_t size)
{
  uint32_t sz = 0u, crc = 0u;
  if (!file_key (name, &sz, &crc) || sz != size)
    return nullptr;
  const uint32_t          nh = name_hash_ci (name);
  pool_tmp<flash_obj_hdr> ht;
  if (ht.p == nullptr)
    return nullptr;
  flash_obj_hdr& h = *ht.p;
  unsigned       old_idx[4];
  unsigned       nold = 0u;
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e) || e.kind != FK_LIBFILE || e.name_hash != nh || !obj_read (e, &h)
          || strcasecmp (h.name, name) != 0)
        continue;
      if (e.key_size == sz && e.key_crc == crc && h.data_bytes == sz)
        {
          pin_extent (e.extent);
          return reinterpret_cast<const uint8_t*> (kAppStoreBase + e.extent + h.data_off);
        }
      if (nold < 4u && !unit_pinned (e.extent))
        old_idx[nold++] = i; /* an older copy: replaced */
    }

  /* Copy it: the file in pieces through a sector buffer, then the header. */
  const uint32_t data_off     = MU_FLASH_SECTOR;
  const uint32_t extent_bytes = data_off + ((sz + MU_FLASH_SECTOR - 1u) & ~(MU_FLASH_SECTOR - 1u));
  uint32_t       extent       = 0u;
  if (extent_alloc (extent_bytes, &extent) != 0)
    {
      shprintf ("exec: no room in the app store for a copy of '%s' (%lu KB)\n", name,
                static_cast<unsigned long> (sz >> 10));
      return nullptr;
    }
  struct copy_t
  {
    uint8_t  buf[MU_FLASH_SECTOR];
    uint32_t fill, off, extent;
    uint16_t machine;
  };
  pool_tmp<copy_t> ct;
  if (ct.p == nullptr)
    return nullptr;
  copy_t& c = *ct.p;
  c.fill = c.off = 0u;
  c.extent       = extent + data_off;
  c.machine      = 0u;
  if (!flash_txn_begin ())
    return nullptr;
  uint32_t got = 0u;
  s_fs_mtx.lock ();
  const int r = fat32_read_chunks (
      &g_fs, name,
      [] (const uint8_t* d, uint32_t n, void* x) {
        copy_t* k = static_cast<copy_t*> (x);
        if (k->off == 0u && k->fill == 0u && n >= 20u)
          k->machine = static_cast<uint16_t> (d[18] | (d[19] << 8));
        std::memcpy (k->buf + k->fill, d, n);
        k->fill += n;
        if (k->fill == MU_FLASH_SECTOR)
          {
            flash_write_bytes (store_rel (k->extent + k->off), k->buf, MU_FLASH_SECTOR);
            k->off += MU_FLASH_SECTOR;
            k->fill = 0u;
          }
        return 0;
      },
      &c, &got);
  s_fs_mtx.unlock ();
  if (r == 0 && c.fill != 0u)
    flash_write_bytes (store_rel (c.extent + c.off), c.buf, c.fill);
  h              = flash_obj_hdr{};
  h.magic        = kObjMagic;
  h.header_bytes = sizeof (h);
  std::snprintf (h.name, sizeof h.name, "%.63s", name);
  h.kind       = FK_LIBFILE;
  h.isa        = c.machine;
  h.file_size  = sz;
  h.file_crc   = crc;
  h.data_off   = data_off;
  h.data_bytes = sz;
  h.crc        = obj_crc (h);
  if (r == 0 && got == sz)
    flash_write_bytes (store_rel (extent), &h, sizeof (h));
  if (!flash_txn_end () || r != 0 || got != sz)
    {
      shprintf ("exec: copying '%s' to the app store failed\n", name);
      return nullptr;
    }
  const uint8_t* f = reinterpret_cast<const uint8_t*> (kAppStoreBase + extent + data_off);
  if (crc32_ieee (f, sz) != crc)
    {
      shprintf ("exec: the app store's copy of '%s' does not match the file\n", name);
      return nullptr;
    }
  flash_dir_ent e{};
  e.magic        = kEntMagic;
  e.state        = 0xFFFFFFFFu;
  e.kind         = FK_LIBFILE;
  e.isa          = c.machine;
  e.name_hash    = nh;
  e.key_size     = sz;
  e.key_crc      = crc;
  e.key_build    = 0u;
  e.extent       = extent;
  e.extent_bytes = extent_bytes;
  pin_extent (extent); /* the dir-full loop below must not take it */
  while (!dir_has_free () && (cache_evict_one () || libfile_evict_one () || unit_evict_one ()))
    {
    }
  e.generation = s_dir_gen + 1u;
  e.crc        = ent_crc (e);
  if (dir_add (e, old_idx, nold) != 0)
    {
      shprintf ("exec: directory add failed for the copy of '%s'\n", name);
      return nullptr;
    }
  shprintf ("  copying %s to the app store (%lu KB)\n", name,
            static_cast<unsigned long> ((sz + 1023u) >> 10));
  return f;
}

/* A free range of `bytes` in the slot's library window, for a unit's
 * globals: after the header, away from the slot's other units. When full,
 * the slot's oldest units not in use go. */
static bool
win_alloc (unsigned slot, uint32_t bytes, uint32_t* off)
{
  bytes = (bytes + 7u) & ~7u;
  for (;;)
    {
      uint32_t cur = (kLibHdrBytes + 7u) & ~7u;
      for (bool moved = true; moved;)
        {
          moved = false;
          for (unsigned i = 1u; i < kFlashDirEntries; ++i)
            {
              flash_dir_ent e;
              std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
              if (!ent_valid (e) || e.kind != FK_LIBUNIT || e.reserved[0] != slot + 1u)
                continue;
              if (cur < e.data_blk + e.data_bytes && e.data_blk < cur + bytes)
                {
                  cur   = (e.data_blk + e.data_bytes + 7u) & ~7u;
                  moved = true;
                }
            }
        }
      if (cur + bytes <= kLibWindow)
        {
          *off = cur;
          return true;
        }
      /* Full: the oldest unit of this slot that this exec does not use. */
      int      victim = -1;
      uint32_t old    = 0xFFFFFFFFu;
      for (unsigned i = 1u; i < kFlashDirEntries; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
          if (ent_valid (e) && e.kind == FK_LIBUNIT && e.reserved[0] == slot + 1u
              && !unit_pinned (e.extent) && e.generation < old)
            {
              old    = e.generation;
              victim = static_cast<int> (i);
            }
        }
      if (victim < 0 || !store_drop_cascade (static_cast<unsigned> (victim)))
        return false;
    }
}

/* The shared unit `u` of the scan for this slot: found in the store, or
 * linked for it and written. `deps`: the refs of the units, by unit id
 * (those it imports from are filled). 0: *out filled.
 *
 * A unit whose members carry the .unix_share marker (and whose imported
 * units are shared the same way) is an FK_LIBSHARE global unit: linked
 * once at a fixed flash code address and fixed VRAM data VAs, with one
 * page-aligned initial data template in the extent. It is not bound to a
 * slot: every process maps its share_va range with TLB_MAP_FIXED from the
 * same template (Copy-on-Write / demand-zero), giving one code copy and
 * private state per process. Other units stay per-slot FK_LIBUNIT. */
static int
unit_get (unsigned slot, const char* filename, lib_scan_t& s, unsigned u, bool guest,
          uint16_t machine, const unit_ref_t* deps, unit_ref_t* out)
{
  /* Scratch lives in tmp_mem (PSRAM app area / SRAM pool), not on the
   * caller's stack: the RISC-V root's main/shell stack is 8 KB. */
  struct scratch_t
  {
    uint8_t              mq[kMaxLibs];
    unit_ref_t           du[kMaxLibs];
    uint8_t              dids[kMaxLibs];
    uint32_t             keyw[3u * kMaxLibs + 2u * kMaxLibs + 1u];
    char                 uname[FAT32_NAME_MAX];
    unsigned             stale[16];
    loader::byte_source* srcs[kMaxLibs];
    bool                 in[kMaxLibs];
    uint8_t              ctor[kMaxLibs];
  };
  tmp_mem scratch_mem (sizeof (scratch_t));
  if (scratch_mem.p == nullptr)
    return -1;
  scratch_t& sc = *new (scratch_mem.p) scratch_t{};
  unsigned   nm = 0u;
  for (unsigned q = 0u; q < s.n; ++q)
    if (s.unit[q] == u)
      sc.mq[nm++] = static_cast<uint8_t> (q);
  /* The units it imports from, in the order met. */
  unsigned nd = 0u;
  for (unsigned k = 0u; k < nm; ++k)
    for (unsigned d = 0u; d < s.n; ++d)
      if (s.dep[sc.mq[k]][d] && s.unit[d] != u)
        {
          bool have = false;
          for (unsigned j = 0u; j < nd && !have; ++j)
            have = sc.dids[j] == s.unit[d];
          if (!have)
            {
              sc.dids[nd] = s.unit[d];
              sc.du[nd++] = deps[s.unit[d]];
            }
        }
  const bool     is_share  = s.unit_share[u];
  const uint32_t want_kind = is_share ? FK_LIBSHARE : FK_LIBUNIT;
  /* The key: the members (name, size, CRC), the units it imports from,
   * the slot (or the fixed-VA share flavor). */
  uint32_t* const keyw = sc.keyw;
  unsigned        kw   = 0u;
  uint32_t ksize = 0u;
  for (unsigned k = 0u; k < nm; ++k)
    {
      keyw[kw++] = name_hash_ci (s.name[sc.mq[k]]);
      keyw[kw++] = s.size[sc.mq[k]];
      keyw[kw++] = s.crc[sc.mq[k]];
      ksize += s.size[sc.mq[k]];
    }
  for (unsigned j = 0u; j < nd; ++j)
    {
      keyw[kw++] = sc.du[j].extent;
      keyw[kw++] = sc.du[j].generation;
    }
  keyw[kw++]        = is_share ? 0x53484152u /* "SHAR" */ : slot;
  const uint32_t kcrc = crc32_ieee (reinterpret_cast<const uint8_t*> (keyw), kw * 4u);
  if (is_share)
    std::snprintf (sc.uname, sizeof sc.uname, "%.50s@share", s.name[sc.mq[0]]);
  else
    std::snprintf (sc.uname, sizeof sc.uname, "%.56s@%u", s.name[sc.mq[0]], slot);
  const uint32_t nh = name_hash_ci (sc.uname);

  pool_tmp<flash_obj_hdr> ht;
  if (ht.p == nullptr)
    return -1;
  flash_obj_hdr& h = *ht.p;
  /* Older copies of it (another build, changed files or libraries it
   * imports from): dropped once the new one is in. */
  unsigned nstale = 0u;
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (ent_valid (e) && e.kind == want_kind && e.name_hash == nh
          && (is_share || e.reserved[0] == slot + 1u) && nstale < 16u)
        sc.stale[nstale++] = i;
      if (!ent_valid (e) || e.kind != want_kind || e.isa != machine || e.key_crc != kcrc
          || e.key_size != ksize || e.key_build != g_build_id
          || e.reserved[0] != (is_share ? 0u : slot + 1u) || e.name_hash != nh
          || !obj_read (e, &h) || h.kind != want_kind || h.nlibfiles != nm)
        continue;
      bool same = true;
      for (unsigned k = 0u; k < nm && same; ++k)
        same = strcasecmp (h.libfiles[k].name, s.name[sc.mq[k]]) == 0;
      if (!same)
        continue;
      unit_ref_fill (e, h, out);
      return 0;
    }

  /* Not there: link it. The sources are flash-XIP memory views (no copy);
   * code is streamed straight into the new extent, writable sections into
   * the slot's library window (or the fixed-VA staged template). */
  loader::memory_byte_source        mem_src[kMaxLibs];
  for (unsigned k = 0u; k < nm; ++k)
    {
      mem_src[k] = loader::memory_byte_source (
          std::span<const std::byte> (reinterpret_cast<const std::byte*> (s.f[sc.mq[k]]),
                                      s.size[sc.mq[k]]));
      sc.srcs[k] = &mem_src[k];
    }
  reloc::stream_layout layout{};
  if (auto me = reloc::measure_split_set_no_init (
          std::span<loader::byte_source* const> (sc.srcs, nm), layout);
      me != loader::error::OK)
    {
      shprintf ("exec: '%s': measuring %s: %s\n", filename, s.name[sc.mq[0]],
                scl_error_name (me));
      return -1;
    }
  const uint32_t code_b = layout.code_bytes, data_b = layout.data_bytes;
  const uint32_t exidx  = layout.exidx_entries * 8u;
  uint32_t       nexp = 0u, strb = 0u;
  for (unsigned k = 0u; k < nm; ++k)
    elf_each_global (elf_view (s.f[sc.mq[k]], s.size[sc.mq[k]]), [&] (const char* sy, bool def) {
      if (def)
        {
          nexp++;
          strb += static_cast<uint32_t> (std::strlen (sy)) + 1u;
        }
      return true;
    });
  const uint32_t exp_max = nexp * 12u + strb;
  if (nexp != 0u && exp_max < nexp * 12u)
    return -1;
  const uint32_t share_pages = (data_b + TLB_PAGE_MASK) & ~TLB_PAGE_MASK;
  const uint32_t share_bytes = is_share ? (share_pages ? share_pages : TLB_PAGE_SIZE) : 0u;
  uint32_t       woff = 0u, share_va = 0u;
  if (is_share)
    {
      if (!share_va_alloc (share_bytes, &share_va))
        {
          shprintf ("cache: '%s': %s: no room in the fixed shared-library data window\n",
                    filename, s.name[sc.mq[0]]);
          return -1;
        }
    }
  else if (!win_alloc (slot, data_b, &woff))
    {
      shprintf ("cache: '%s': %s: its globals (%lu B) do not fit in slot %u's library window\n",
                filename, s.name[sc.mq[0]], static_cast<unsigned long> (data_b), slot);
      return -1;
    }
  const uint32_t code_off    = MU_FLASH_SECTOR;
  /* The export table starts at a sector boundary (the streamed code's last
   * sector is padded; it is never rewritten), then the data image. */
  const uint32_t export_abs  = (code_off + code_b + MU_FLASH_SECTOR - 1u)
                               & ~(MU_FLASH_SECTOR - 1u);
  const uint32_t data_off    = (export_abs + exp_max + MU_FLASH_SECTOR - 1u)
                               & ~(MU_FLASH_SECTOR - 1u);
  const uint32_t data_store  = is_share ? share_bytes : data_b;
  const uint32_t exp_need    = data_off + data_store;
  const uint32_t extent_bytes
      = (exp_need + MU_FLASH_SECTOR - 1u) & ~(MU_FLASH_SECTOR - 1u);
  uint32_t extent = 0u;
  if (extent_alloc (extent_bytes, &extent) != 0)
    {
      shprintf ("cache: no extent for %s (%lu bytes)\n", s.name[sc.mq[0]],
                static_cast<unsigned long> (extent_bytes));
      return -1;
    }
  uint8_t* const   win      = proc_lib_window_ensure (proc_at (slot));
  if (win == nullptr && !is_share)
    {
      shprintf ("exec: '%s': no free PSRAM library window (lib_area_kb / lib_window_kb = %u)\n",
                filename, kLibWindows);
      return -1;
    }
  const uint32_t   win_base = win != nullptr ? static_cast<uint32_t> (reinterpret_cast<uintptr_t> (win)) : 0u;
  lib_hdr_t* const whdr     = reinterpret_cast<lib_hdr_t*> (win);
  /* Shared units stage their initial data in the window after the header
   * (transient: written to flash at once), or in a temporary block when the
   * data is larger than the slot window. */
  std::optional<tmp_mem> share_extra;
  uint8_t*               dbuf = nullptr;
  const uint32_t         dbuf_cap = is_share ? share_bytes : data_b;
  if (is_share && (win == nullptr || share_bytes > kLibWindow - kLibHdrBytes))
    {
      share_extra.emplace (share_bytes);
      if (!share_extra->p)
        {
          shprintf ("cache: '%s': %s: no temporary block for its %lu B data\n", filename,
                    s.name[sc.mq[0]], static_cast<unsigned long> (share_bytes));
          return -1;
        }
      dbuf = share_extra->p;
    }
  else
    dbuf = win + (is_share ? kLibHdrBytes : woff);
  const uint32_t data_run = is_share ? share_va : win_base + woff;
  /* Workspace: the flash sink's sector, SCL's chunk scratch, and the exidx
   * entry buffer (only proportional to the number of unwind entries). */
  const uint32_t scratch_bytes = 4096u + 8u;
  const uint64_t exidx_bytes64 = uint64_t (layout.exidx_entries) * 8u;
  if (exidx_bytes64 > 0xffffffffu || layout.exidx_entries > 0xffffffffu / 8u)
    return -1;
  const uint32_t exidx_bytes = static_cast<uint32_t> (exidx_bytes64);
  if (4096u > 0xffffffffu - scratch_bytes)
    return -1;
  const uint32_t work_bytes = 4096u + scratch_bytes + exidx_bytes + 8u;
  tmp_mem        work (work_bytes);
  if (!work.p)
    {
      shprintf ("cache: '%s': %s: no temporary block for the streaming link\n", filename,
                s.name[sc.mq[0]]);
      return -1;
    }
  uint8_t* const sink_sector = work.p;
  uint8_t* const scratch     = work.p + 4096u;
  std::byte* const exidx_buf =
      reinterpret_cast<std::byte*> (work.p + 4096u + scratch_bytes);
  lib_link_t link{ guest,
                   is_share ? kShareSysVa
                            : static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&whdr->sys)),
                   nullptr, sc.du, nd };
  reloc::module_set& ls  = *s.set[0];
  const uint32_t     run = kAppStoreBase + extent + code_off;
  std::memset (dbuf, 0, dbuf_cap);
  if (!flash_txn_begin ())
    return -1;
  flash_code_sink sink{ extent, code_off, run, 0u, 0u, sink_sector, false };
  reloc::stream_options opt{};
  opt.code_run = run;
  opt.sink     = reloc::stream_sink{ flash_code_sink_write, &sink };
  opt.scratch  = std::span<std::byte> (reinterpret_cast<std::byte*> (scratch), scratch_bytes);
  opt.exidx    = std::span<std::byte> (exidx_buf, exidx_bytes);
  const loader::error le = reloc::load_split_set_stream_no_init (
      std::span<loader::byte_source* const> (sc.srcs, nm), opt,
      reloc::area{ std::span<std::byte> (reinterpret_cast<std::byte*> (dbuf), dbuf_cap),
                   data_run },
      loader::symbol_source{ link_resolve, &link }, ls, true);
  if (le != loader::error::OK)
    {
      if (is_share)
        shprintf ("exec: '%s': linking %s as a shared fixed-VA library: %s\n", filename,
                  s.name[sc.mq[0]], scl_error_name (le));
      else
        shprintf ("exec: '%s': linking %s for slot %u: %s\n", filename, s.name[sc.mq[0]], slot,
                  scl_error_name (le));
      flash_txn_end ();
      return -1;
    }
  if (!flash_code_sink_finish (&sink) || sink.flushed != layout.code_bytes)
    {
      flash_txn_end ();
      shprintf ("exec: '%s': linking %s: code stream incomplete\n", filename, s.name[sc.mq[0]]);
      return -1;
    }
  const uint32_t code_used = layout.code_bytes, data_used = layout.data_bytes;
  /* The export table, streamed after the code (entries, then names; no RAM
   * copy of the table). */
  auto blob_append = [&] (flash_code_sink* w, const void* data, uint32_t len) -> bool {
    const uint8_t* p = static_cast<const uint8_t*> (data);
    while (len != 0u)
      {
        uint32_t n = MU_FLASH_SECTOR - w->fill;
        if (n > len)
          n = len;
        std::memcpy (w->sector + w->fill, p, n);
        w->fill += n;
        p += n;
        len -= n;
        if (w->fill == MU_FLASH_SECTOR)
          {
            flash_write_bytes (store_rel (w->extent + w->code_off + w->flushed), w->sector,
                               MU_FLASH_SECTOR);
            if (s_txn_failed)
              return false;
            w->flushed += MU_FLASH_SECTOR;
            w->fill = 0u;
          }
      }
    return true;
  };
  flash_code_sink exp_w{ extent, export_abs, 0u, 0u, 0u, sink_sector, false };
  uint32_t        ne = 0u, so = nexp * 12u;
  bool            exp_ok = true;
  for (unsigned k = 0u; k < nm && exp_ok; ++k)
    elf_each_global (elf_view (s.f[sc.mq[k]], s.size[sc.mq[k]]), [&] (const char* sy, bool def) {
      if (!exp_ok)
        return false;
      if (!def || ne == nexp)
        return true;
      const uint32_t a = reloc::sym (ls.mods[k], sy);
      if (a == 0u)
        return true;
      const uint32_t l = static_cast<uint32_t> (std::strlen (sy)) + 1u;
      uint32_t       ent[3] = { sym_hash (sy), a, so };
      exp_ok = blob_append (&exp_w, ent, 12u);
      so += l;
      ne++;
      return exp_ok;
    });
  /* Pad unused entry slots up to nexp * 12 (the names start there). */
  uint32_t pad = nexp * 12u - ne * 12u;
  uint8_t  zeros[64] = {};
  while (exp_ok && pad != 0u)
    {
      const uint32_t n = pad < sizeof zeros ? pad : static_cast<uint32_t> (sizeof zeros);
      exp_ok = blob_append (&exp_w, zeros, n);
      pad -= n;
    }
  const uint32_t names_start = nexp * 12u;
  (void)names_start;
  for (unsigned k = 0u; k < nm && exp_ok; ++k)
    elf_each_global (elf_view (s.f[sc.mq[k]], s.size[sc.mq[k]]), [&] (const char* sy, bool def) {
      if (!exp_ok)
        return false;
      if (!def)
        return true;
      const uint32_t a = reloc::sym (ls.mods[k], sy);
      if (a == 0u)
        return true;
      exp_ok = blob_append (&exp_w, sy, static_cast<uint32_t> (std::strlen (sy)) + 1u);
      return exp_ok;
    });
  if (exp_ok && exp_w.fill != 0u)
    {
      flash_write_bytes (store_rel (extent + export_abs + exp_w.flushed), exp_w.sector,
                         exp_w.fill);
      if (s_txn_failed)
        exp_ok = false;
      exp_w.flushed += exp_w.fill;
      exp_w.fill = 0u;
    }
  if (!exp_ok || so > data_off - export_abs)
    {
      flash_txn_end ();
      shprintf ("exec: '%s': linking %s: export table failed\n", filename, s.name[sc.mq[0]]);
      return -1;
    }
  const uint32_t exp_len = so;

  h = flash_obj_hdr{};
  h.magic        = kObjMagic;
  h.header_bytes = sizeof (h);
  std::snprintf (h.name, sizeof h.name, "%s", sc.uname);
  h.kind       = want_kind;
  h.isa        = machine;
  h.file_size  = ksize;
  h.file_crc   = kcrc;
  h.build_id   = g_build_id;
  h.code_off   = code_off;
  h.code_bytes = code_used;
  h.data_off   = data_off;
  h.data_bytes = is_share ? share_bytes : data_used;
  h.lib_exidx_off   = exidx ? code_off + layout.exidx_offset : 0u;
  h.lib_exidx_count = layout.exidx_entries;
  for (unsigned k = 0u; k < nm; ++k)
    sc.in[sc.mq[k]] = true;
  const unsigned nc = lib_ctor_order (s, sc.in, sc.ctor);
  for (unsigned c = 0u; c < nc; ++c)
    {
      unsigned k = 0u;
      while (k < nm && sc.mq[k] != sc.ctor[c])
        k++;
      uint32_t ib, ic, fb, fc;
      if (k == nm || !module_rt (ls.mods[k], &ib, &ic, &fb, &fc))
        {
          shprintf ("exec: '%s': more than one .init_array/.fini_array section\n", s.name[sc.ctor[c]]);
          flash_txn_end ();
          return -1;
        }
      if (is_share)
        h.libs[c] = { ic ? ib : 0u, ic, fc ? fb : 0u, fc }; /* absolute fixed VAs */
      else
        h.libs[c] = { ic ? ib - win_base : 0u, ic, fc ? fb - win_base : 0u, fc };
    }
  h.nlibs     = nc;
  h.nlibfiles = nm;
  for (unsigned k = 0u; k < nm; ++k)
    {
      std::snprintf (h.libfiles[k].name, sizeof h.libfiles[k].name, "%s", s.name[sc.mq[k]]);
      h.libfiles[k].size = s.size[sc.mq[k]];
      h.libfiles[k].crc  = s.crc[sc.mq[k]];
    }
  h.slot   = is_share ? 0u : slot + 1u;
  h.nunits = nd;
  for (unsigned j = 0u; j < nd; ++j)
    h.units[j] = { sc.du[j].extent, sc.du[j].generation };
  h.win_off       = is_share ? 0u : woff;
  h.win_bytes     = is_share ? 0u : data_b;
  h.share_va      = share_va;
  h.share_bytes   = share_bytes;
  h.exports_off   = export_abs;
  h.nexports      = ne;
  h.exports_bytes = exp_len;
  h.crc           = obj_crc (h);
  flash_write_bytes (store_rel (extent), &h, sizeof (h));
  if (is_share)
    flash_write_bytes (store_rel (extent + data_off), dbuf, share_bytes);
  else if (data_used != 0u)
    flash_write_bytes (store_rel (extent + data_off), dbuf, data_used);
  if (!flash_txn_end ())
    return -1;

  flash_dir_ent e{};
  e.magic        = kEntMagic;
  e.state        = 0xFFFFFFFFu;
  e.kind         = want_kind;
  e.isa          = machine;
  e.name_hash    = nh;
  e.key_size     = ksize;
  e.key_crc      = kcrc;
  e.key_build    = g_build_id;
  e.extent       = extent;
  e.extent_bytes = extent_bytes;
  e.data_blk     = is_share ? 0u : woff;
  e.data_bytes   = is_share ? 0u : data_b;
  e.generation   = s_dir_gen + 1u;
  e.reserved[0]  = is_share ? 0u : slot + 1u;
  e.crc          = ent_crc (e);
  while (!dir_has_free () && (cache_evict_one () || libfile_evict_one () || unit_evict_one ()))
    {
    }
  e.generation = s_dir_gen + 1u;
  e.crc        = ent_crc (e);
  if (dir_add (e) != 0)
    {
      shprintf ("cache: directory add failed (%s)\n", sc.uname);
      return -1;
    }
  if (is_share)
    shprintf ("  linking %s as a shared fixed-VA library in flash (%lu KB code, %lu B data at 0x%08lx)\n",
              s.name[sc.mq[0]], static_cast<unsigned long> ((code_used + 1023u) >> 10),
              static_cast<unsigned long> (data_used), static_cast<unsigned long> (share_va));
  else
    shprintf ("  linking %s for slot %u in flash (%lu KB code, %lu B globals at +%lu)\n",
              s.name[sc.mq[0]], slot, static_cast<unsigned long> ((code_used + 1023u) >> 10),
              static_cast<unsigned long> (data_used), static_cast<unsigned long> (woff));
  unit_ref_fill (e, h, out);
  /* The older copies, with what was linked against them (the next exec
   * of those apps links them again); one in use stays until next time. */
  for (unsigned k = 0u; k < nstale; ++k)
    {
      flash_dir_ent x;
      std::memcpy (&x, dir_ent_at (s_dir_copy, sc.stale[k]), sizeof (x));
      if (ent_valid (x) && x.kind == e.kind && x.name_hash == nh && x.extent != e.extent)
        (void)store_drop_cascade (sc.stale[k]);
    }
  return 0;
}

/* Set the slot up to run from the cache entry `e` (header h): its globals
 * are in data_blk; its libraries' header is filled (the shared units'
 * globals copied to the slot's window). 0: ready; 1: a unit is gone. */
static int
cache_setup (unsigned slot, const flash_dir_ent& e, const flash_obj_hdr& h, uint8_t* data_blk,
             const app_needs_t& nd, bool guest)
{
  proc_slot_t*   p             = proc_at (slot);
  p->is_guest                  = guest;
  const uint32_t data_blk_addr = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (data_blk));
  lib_hdr_t*     hdr           = nullptr;
  uint8_t*       win           = nullptr;
  if (h.slot != 0u || h.nunits != 0u)
    {
      win = proc_lib_window_ensure (p);
      if (win == nullptr)
        return 1;
    }
  if (h.slot != 0u)
    hdr = reinterpret_cast<lib_hdr_t*> (win);
  else if (h.has_lib_hdr != 0u)
    hdr = reinterpret_cast<lib_hdr_t*> (data_blk + h.lib_hdr_off);
  p->nux    = 0u;
  p->nlibs  = 0u;
  p->nshares = 0u;
  p->lib_hdr = hdr;
  if (hdr != nullptr)
    {
      hdr->sys   = guest ? 0u : static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&g_unix_api));
      hdr->nlibs = 0u;
      hdr->nx    = 0u;
      pool_tmp<flash_obj_hdr> ut;
      if (ut.p == nullptr)
        return 1;
      flash_obj_hdr& uh  = *ut.p;
      const uint32_t wb  = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (win));
      for (unsigned k = 0u; k < h.nunits && k < kMaxLibs; ++k)
        {
          const unsigned ui = unit_find_ref (h.units[k].extent, h.units[k].generation);
          flash_dir_ent  ue;
          if (ui == 0u)
            return 1;
          std::memcpy (&ue, dir_ent_at (s_dir_copy, ui), sizeof (ue));
          if (!obj_read (ue, &uh))
            return 1;
          if (ue.kind == FK_LIBSHARE)
            {
              if (uh.kind != FK_LIBSHARE || uh.share_bytes == 0u
                  || (uh.share_bytes & TLB_PAGE_MASK) != 0u
                  || uh.share_va < kShareVaBase
                  || uh.share_va + uh.share_bytes > kShareVaEnd
                  || p->nshares >= kMaxLibs)
                return 1;
              proc_slot_t::proc_share_t& ps = p->shares[p->nshares];
              ps.extent                     = ue.extent;
              ps.generation                 = ue.generation;
              p->nshares++;
              for (unsigned c = 0u; c < uh.nlibs && hdr->nlibs < kMaxLibs; ++c)
                hdr->rt[hdr->nlibs++] = { uh.libs[c].init_count ? uh.libs[c].init_off : 0u,
                                          uh.libs[c].init_count,
                                          uh.libs[c].fini_count ? uh.libs[c].fini_off : 0u,
                                          uh.libs[c].fini_count };
              if (uh.lib_exidx_count != 0u)
                {
                  const uint32_t code = kAppStoreBase + ue.extent + uh.code_off;
                  const uint32_t tab  = kAppStoreBase + ue.extent + uh.lib_exidx_off;
                  if (hdr->nx >= LIB_HDR_MAX)
                    return 1;
                  hdr->x[hdr->nx++] = { code, uh.code_bytes, tab, uh.lib_exidx_count };
                  if (!guest)
                    {
                      if (!share_exidx_ref (code, uh.code_bytes, tab, uh.lib_exidx_count))
                        return 1;
                    }
                }
              continue;
            }
          if (ue.kind != FK_LIBUNIT || uh.win_off + uh.win_bytes > kLibWindow
              || uh.data_bytes > uh.win_bytes)
            return 1;
          std::memcpy (win + uh.win_off,
                       reinterpret_cast<const void*> (kAppStoreBase + ue.extent + uh.data_off),
                       uh.data_bytes);
          std::memset (win + uh.win_off + uh.data_bytes, 0, uh.win_bytes - uh.data_bytes);
          for (unsigned c = 0u; c < uh.nlibs && hdr->nlibs < kMaxLibs; ++c)
            hdr->rt[hdr->nlibs++] = { uh.libs[c].init_count ? wb + uh.libs[c].init_off : 0u,
                                      uh.libs[c].init_count,
                                      uh.libs[c].fini_count ? wb + uh.libs[c].fini_off : 0u,
                                      uh.libs[c].fini_count };
          if (uh.lib_exidx_count != 0u)
            {
              const uint32_t code = kAppStoreBase + ue.extent + uh.code_off;
              const uint32_t tab  = kAppStoreBase + ue.extent + uh.lib_exidx_off;
              if (hdr->nx >= LIB_HDR_MAX)
                return 1;
              hdr->x[hdr->nx++] = { code, uh.code_bytes, tab, uh.lib_exidx_count };
              if (!guest)
                {
                  dl_exidx_register (code, uh.code_bytes, tab,
                                     static_cast<int> (uh.lib_exidx_count));
                  if (p->nux < LIB_HDR_MAX)
                    p->ux[p->nux++] = code;
                }
            }
        }
      for (unsigned c = 0u; c < h.nlibs && hdr->nlibs < kMaxLibs; ++c)
        hdr->rt[hdr->nlibs++] = { h.libs[c].init_count ? data_blk_addr + h.libs[c].init_off : 0u,
                                  h.libs[c].init_count,
                                  h.libs[c].fini_count ? data_blk_addr + h.libs[c].fini_off : 0u,
                                  h.libs[c].fini_count };
      p->nlibs = static_cast<uint8_t> (hdr->nlibs);
    }

  p->from_flash    = true;
  p->flash_extent  = e.extent;
  p->globals_blk   = data_blk;
  p->globals_len   = h.data_bytes_mem;
  p->code_base     = kAppStoreBase + e.extent + h.code_off;
  p->code_blk      = nullptr;
  p->code_paged    = false;
  p->code_owner    = 0u;
  p->code_evict_req = 0u;
  p->code_span_pages = 0u;
  p->code_main_pages = 0u;
  p->code_overlay_pages = 0u;
  p->code_overlay_used = 0u;
  p->code_backing_token = 0u;
  p->code_overlay_token = 0u;
  p->code_overlay_extent = 0u;
  p->code_rx_pages = 0u;
  std::memset (p->code_fixed_map, 0, sizeof p->code_fixed_map);
  p->lib_code_base = 0u;
  p->entry_off     = h.entry_off;
  p->code_len      = h.file_size;
  p->init_base     = data_blk_addr + h.app_init_off;
  p->init_count    = h.app_init_count;
  p->fini_base     = data_blk_addr + h.app_fini_off;
  p->fini_count    = h.app_fini_count;
  p->stack_sz      = nd.stack;
  p->stack_lo      = p->stack_blk ? p->stack_blk : p->blk + nd.heap;
  p->tstack_sz     = nd.thread_stack;
  p->is_elf        = true;
  if (!guest)
    {
#if ELF_NATIVE_RT
      app_heap_init (p, p->blk, p->blk + nd.heap);
#else
      p->heap_lo = p->blk;
      p->heap_hi = p->blk + nd.heap;
#endif
    }
  else
    {
      p->heap_lo = p->blk;
      p->heap_hi = p->blk + nd.heap;
    }
  cache_set_unix_sys (data_blk, h.unix_sys_off, h.has_unix_sys != 0u, guest);
  cache_register_exidx (p->code_base, h.code_bytes, e.extent, h.app_exidx_off,
                        h.app_exidx_count);
  return 0;
}

/* Undo cache_setup's unwind registrations (a start that does not go on). */
static void
cache_unsetup (proc_slot_t* p)
{
  dl_exidx_unregister (p->code_base);
  for (unsigned k = 0u; k < p->nux; ++k)
    dl_exidx_unregister (p->ux[k]);
  share_unref_all (p);
  p->nux     = 0u;
  p->nlibs   = 0u;
  p->lib_hdr = nullptr;
}

static unsigned cache_same_name (const char* filename, unsigned slot, const flash_dir_ent& ne,
                                 unsigned* idx, flash_dir_ent* ents, unsigned max);

/* Streamed version of app_link for the flash cache: the app's per-app
 * libraries and the app itself are measured and linked directly into the
 * sink (the new flash extent); writable sections go to the RAM data area.
 * `srcs` is in the same order as the old image list (per-app libs, app last). */
static int
app_link_stream (const char* filename, std::span<loader::byte_source* const> srcs,
                 lib_scan_t* s, reloc::stream_options& opt, reloc::area data,
                 const lib_link_t& link, const reloc::stream_layout& layout,
                 app_link_out_t* out)
{
  std::memset (out, 0, sizeof (*out));
  const loader::symbol_source src{ link_resolve, const_cast<lib_link_t*> (&link) };
  reloc::module_set* const    gs = s != nullptr ? s->set[1] : nullptr;
  if (gs == nullptr)
    {
      shprintf ("exec: '%s': no module set for its libraries\n", filename);
      return -1;
    }
  const loader::error e = reloc::load_split_set_stream_no_init (srcs, opt, data, src, *gs, true);
  if (e != loader::error::OK)
    {
      if (s != nullptr && s->napp != 0u)
        {
          shprintf ("exec: '%s' with its libraries:", filename);
          for (unsigned q = 0u; q < s->n; ++q)
            if (!s->shared[q])
              shprintf (" %s", s->name[q]);
          shprintf (": %s\n", scl_error_name (e));
        }
      else
        shprintf ("exec: '%s': %s\n", filename, scl_error_name (e));
      return -1;
    }
  reloc::module* const m = &gs->mods[srcs.size () - 1u];
  out->code_run   = m->code_run;
  out->code_used  = m->used;
  out->data_run   = m->data_run;
  out->data_used  = m->data_used;
  out->exidx_base = layout.exidx_entries ? m->code_run + layout.exidx_offset : 0u;
  out->exidx_count = layout.exidx_entries;
  const uint32_t entry = reloc::sym (*m, "app_entry");
  if (entry == 0u)
    {
      shprintf ("exec: '%s': no app_entry symbol (extern \"C\" int app_entry (const unix_api_t*, uint32_t))\n",
                filename);
      return -1;
    }
  out->entry_off = (entry & ~1u) - m->code_run;
  if (!module_rt (*m, &out->init_base, &out->init_count, &out->fini_base, &out->fini_count))
    {
      shprintf ("exec: '%s': more than one .init_array/.fini_array section\n", filename);
      return -1;
    }
  out->unix_sys = reloc::sym (*m, "__unix_sys");
  if (s != nullptr && s->napp != 0u)
    {
      uint8_t mod_of[kMaxLibs];
      unsigned k = 0u;
      for (unsigned q = 0u; q < s->n; ++q)
        if (!s->shared[q])
          mod_of[q] = static_cast<uint8_t> (k++);
      bool in[kMaxLibs] = {};
      for (unsigned q = 0u; q < s->n; ++q)
        in[q] = !s->shared[q];
      uint8_t        ctor[kMaxLibs];
      const unsigned nc = lib_ctor_order (*s, in, ctor);
      for (unsigned c = 0u; c < nc; ++c)
        {
          uint32_t ib, ic, fb, fc;
          if (!module_rt (gs->mods[mod_of[ctor[c]]], &ib, &ic, &fb, &fc))
            {
              shprintf ("exec: '%s': more than one .init_array/.fini_array section\n",
                        s->name[ctor[c]]);
              return -1;
            }
          out->rt[c] = { ib, ic, fb, fc };
        }
      out->nrt = nc;
    }
  return 0;
}

/* Fill a cache entry for the app `app` (flen bytes, CRC crc), then set the
 * slot up to run from flash. Code is streamed into the extent (no RAM copy
 * of the code, no whole-file RAM copy); globals go to the fixed PSRAM cache
 * data block. 0: cached and ready; 1: not cached (fall back); -1: error. */
static int __attribute__ ((noinline))
cache_build (unsigned slot, const char* filename, const elf_view& app, uint32_t flen,
             uint32_t crc, uint16_t machine, const app_needs_t& nd, bool guest)
{
  proc_slot_t* p = proc_at (slot);
  if (!s_flash_ready || !app_area_ok () || s_cache_disabled || flen < 52u)
    return 1;
  lib_scan_t& s = s_scan;
  struct pins_guard_t
  {
    ~pins_guard_t () { pins_clear (); }
  } pins_guard;

  /* Workspace for the library scan: module sets, the file list and pins. */
  const bool rv_app = guest != (ROOT_RV != 0);
  lib_list_t ll{ nullptr, 0u, 0u, rv_app ? "-riscv.lib" : "-arm.lib" };
  s_fs_mtx.lock ();
  (void)fat32_list_root (&g_fs, lib_list_cb, &ll);
  s_fs_mtx.unlock ();
  const unsigned nfiles = ll.n;
  const uint32_t set_bytes = (sizeof (reloc::module_set) + 7u) & ~7u;
  const uint64_t ws64 = uint64_t (2u) * set_bytes + uint64_t (nfiles + kMaxLibs) * 4u
                        + uint64_t (nfiles) * sizeof (lib_file_t) + 16u + 8192u;
  if (ws64 > 0xffffffffu)
    return 1;
  tmp_mem ws (static_cast<uint32_t> (ws64));
  if (!ws.p)
    {
      cache_note ("no workspace");
      return 1;
    }
  if (lib_scan (filename, app, ws.p, 0u, static_cast<uint32_t> (ws64), guest, &s) != 0)
    {
      cache_note ("library scan failed");
      return 1;
    }
  if (s.n != 0u && proc_lib_window_ensure (p) == nullptr)
    {
      shprintf ("exec: '%s': no free PSRAM library window (lib_area_kb / lib_window_kb = %u)\n",
                filename, kLibWindows);
      cache_note ("no library window");
      return 1;
    }
  if (s.set[1] == nullptr)
    {
      /* No library imports: lib_scan returned before placing the sets. */
      s.set[0] = new (ws.p) reloc::module_set{};
      s.set[1] = new (ws.p + set_bytes) reloc::module_set{};
    }

  /* Its shared libraries: the units of this slot, dependencies first. */
  struct scratch_t
  {
    unit_ref_t           refs[kMaxLibs];
    loader::byte_source* srcs[kMaxLibs + 1u];
  };
  tmp_mem scratch_mem (sizeof (scratch_t));
  if (scratch_mem.p == nullptr)
    {
      cache_note ("no workspace");
      return 1;
    }
  scratch_t& sc = *new (scratch_mem.p) scratch_t{};
  static unit_ref_t by_unit[kMaxLibs];
  unsigned          nu = 0u;
  struct unpin_t
  {
    ~unpin_t () { pins_clear (); }
  } unpin;
  for (unsigned k = 0u; k < s.nunits; ++k)
    {
      const unsigned u = s.uorder[k];
      unsigned       q = 0u;
      while (q < s.n && s.unit[q] != u)
        q++;
      if (q == s.n || !s.shared[q])
        continue;
      if (unit_get (slot, filename, s, u, guest, machine, by_unit, &by_unit[u]) != 0)
        {
          cache_note ("shared library failed");
          return 1;
        }
      sc.refs[nu++] = by_unit[u];
      pin_extent (by_unit[u].extent);
    }
  bool bound = false;
  for (unsigned k = 0u; k < nu; ++k)
    bound = bound || !sc.refs[k].share;

  /* The app and the per-app libraries linked with it: sources, measure. */
  loader::memory_byte_source app_mem;
  loader::byte_source*       app_src = app.s;
  if (app_src == nullptr)
    {
      app_mem = loader::memory_byte_source (std::span<const std::byte> (
          reinterpret_cast<const std::byte*> (app.f), app.n));
      app_src = &app_mem;
    }
  loader::memory_byte_source        lib_src[kMaxLibs];
  unsigned                          ksrc = 0u;
  for (unsigned q = 0u; q < s.n; ++q)
    if (!s.shared[q])
      {
        lib_src[ksrc] = loader::memory_byte_source (
            std::span<const std::byte> (reinterpret_cast<const std::byte*> (s.f[q]),
                                        s.size[q]));
        sc.srcs[ksrc] = &lib_src[ksrc];
        ksrc++;
      }
  sc.srcs[ksrc++] = app_src;
  reloc::stream_layout layout{};
  if (auto me = reloc::measure_split_set_no_init (
          std::span<loader::byte_source* const> (sc.srcs, ksrc), layout);
      me != loader::error::OK)
    {
      shprintf ("exec: '%s': measuring: %s\n", filename, scl_error_name (me));
      cache_note ("measure failed");
      return 1;
    }
  const uint32_t data_b = layout.data_bytes;
  const bool     hdr_in_blk = !bound && (s.napp != 0u || nu != 0u);
  const uint32_t grp_off    = hdr_in_blk ? kLibHdrBytes : 0u;
  uint32_t       data_mem   = (grp_off + data_b + 7u) & ~7u;
  if (data_mem == 0u)
    data_mem = kAppAreaAlign;

  if (!proc_take_sram (p, nd.heap, nd.stack))
    {
      cache_note ("no SRAM pool block");
      shprintf ("cache: no SRAM pool block\n");
      return 1;
    }
  uint8_t* data_blk = blk_alloc (s_cdata, data_mem);
  while (data_blk == nullptr && cache_evict_one ())
    data_blk = blk_alloc (s_cdata, data_mem);
  auto fail = [&] (const char* what) {
    cache_note (what);
    shprintf ("cache: %s\n", what);
    if (data_blk != nullptr)
      blk_free (s_cdata, data_blk);
    proc_free_sram (p);
    return 1;
  };
  if (data_blk == nullptr)
    return fail ("no globals block");
  std::memset (data_blk, 0, data_mem);
  const uint32_t data_blk_addr = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (data_blk));

  const uint32_t code_off = MU_FLASH_SECTOR;
  const uint32_t data_off
      = (code_off + layout.code_bytes + MU_FLASH_SECTOR - 1u) & ~(MU_FLASH_SECTOR - 1u);
  const uint32_t extent_bytes
      = data_off + ((data_mem + MU_FLASH_SECTOR - 1u) & ~(MU_FLASH_SECTOR - 1u));
  uint32_t extent = 0u;
  if (extent_alloc (extent_bytes, &extent) != 0)
    return fail ("no extent");

  const uint32_t scratch_bytes = 4096u + 8u;
  const uint64_t exidx64       = uint64_t (layout.exidx_entries) * 8u;
  if (exidx64 > 0xffffffffu || layout.exidx_entries > 0xffffffffu / 8u)
    return fail ("bad exidx count");
  const uint32_t exidx_bytes = static_cast<uint32_t> (exidx64);
  if (4096u > 0xffffffffu - scratch_bytes)
    return fail ("bad workspace");
  const uint32_t work_bytes = 4096u + scratch_bytes + exidx_bytes + 8u;
  tmp_mem        work (work_bytes);
  if (!work.p)
    return fail ("no temporary block for the streaming link");
  uint8_t* const sink_sector = work.p;
  uint8_t* const scratch     = work.p + 4096u;
  std::byte* const exidx_buf =
      reinterpret_cast<std::byte*> (work.p + 4096u + scratch_bytes);

  lib_hdr_t* hdr = bound ? reinterpret_cast<lib_hdr_t*> (lib_window_of (p))
                         : (hdr_in_blk ? reinterpret_cast<lib_hdr_t*> (data_blk) : nullptr);
  lib_link_t link{ guest,
                   hdr ? static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&hdr->sys)) : 0u,
                   nullptr, sc.refs, nu };
  static app_link_out_t s_link_out;
  app_link_out_t&        a = s_link_out;
  const uint32_t         run = kAppStoreBase + extent + code_off;
  if (!flash_txn_begin ())
    return fail ("flash transaction failed");
  flash_code_sink sink{ extent, code_off, run, 0u, 0u, sink_sector, false };
  reloc::stream_options opt{};
  opt.code_run = run;
  opt.sink     = reloc::stream_sink{ flash_code_sink_write, &sink };
  opt.scratch  = std::span<std::byte> (reinterpret_cast<std::byte*> (scratch), scratch_bytes);
  opt.exidx    = std::span<std::byte> (exidx_buf, exidx_bytes);
  if (app_link_stream (filename, std::span<loader::byte_source* const> (sc.srcs, ksrc), &s, opt,
                       reloc::area{ std::span<std::byte> (
                                        reinterpret_cast<std::byte*> (data_blk + grp_off),
                                        data_mem - grp_off),
                                    data_blk_addr + grp_off },
                       link, layout, &a)
      != 0)
    {
      flash_txn_end ();
      return fail ("app link failed");
    }
  if (!flash_code_sink_finish (&sink) || sink.flushed != layout.code_bytes)
    {
      flash_txn_end ();
      return fail ("code stream incomplete");
    }

  pool_tmp<flash_obj_hdr> ht;
  if (ht.p == nullptr)
    {
      flash_txn_end ();
      return fail ("no pool block for the object header");
    }
  flash_obj_hdr& h = *ht.p;
  h                = flash_obj_hdr{};
  h.magic          = kObjMagic;
  h.header_bytes   = sizeof (h);
  std::snprintf (h.name, sizeof h.name, "%s", filename);
  h.kind           = FK_APP;
  h.isa            = machine;
  h.file_size      = flen;
  h.file_crc       = crc;
  h.build_id       = g_build_id;
  h.code_off       = code_off;
  h.code_bytes     = a.code_used;
  h.data_off       = data_off;
  h.data_bytes     = data_mem;
  h.data_blk       = data_blk_addr - kAppAreaBase;
  h.data_bytes_mem = data_mem;
  h.entry_off      = a.entry_off;
  h.app_data_bytes = a.data_used;
  h.lib_data_off   = grp_off;
  h.lib_hdr_off    = 0u;
  h.has_lib_hdr    = hdr != nullptr ? 1u : 0u;
  h.app_init_off   = a.init_count ? a.init_base - data_blk_addr : 0u;
  h.app_init_count = a.init_count;
  h.app_fini_off   = a.fini_count ? a.fini_base - data_blk_addr : 0u;
  h.app_fini_count = a.fini_count;
  h.app_exidx_off  = a.exidx_count ? a.exidx_base - kAppStoreBase - extent : 0u;
  h.app_exidx_count = a.exidx_count;
  h.unix_sys_off   = a.unix_sys ? a.unix_sys - data_blk_addr : 0u;
  h.has_unix_sys   = a.unix_sys ? 1u : 0u;
  h.needs_stack    = nd.stack;
  h.needs_heap     = nd.heap;
  h.needs_thread_stack = nd.thread_stack;
  h.nlibs          = a.nrt;
  for (unsigned i = 0u; i < a.nrt; ++i)
    h.libs[i] = { a.rt[i].init_count ? a.rt[i].init_base - data_blk_addr : 0u, a.rt[i].init_count,
                  a.rt[i].fini_count ? a.rt[i].fini_base - data_blk_addr : 0u, a.rt[i].fini_count };
  h.nlibfiles = 0u;
  for (unsigned q = 0u; q < s.n; ++q)
    if (!s.shared[q])
      {
        flash_libfile_disk& lf = h.libfiles[h.nlibfiles++];
        std::snprintf (lf.name, sizeof lf.name, "%s", s.name[q]);
        lf.size = s.size[q];
        lf.crc  = s.crc[q];
      }
  h.slot   = bound ? slot + 1u : 0u;
  h.nunits = nu;
  for (unsigned k = 0u; k < nu; ++k)
    h.units[k] = { sc.refs[k].extent, sc.refs[k].generation };
  h.crc = obj_crc (h);

  flash_write_bytes (store_rel (extent), &h, sizeof (h));
  flash_write_bytes (store_rel (extent + data_off), data_blk, data_mem);
  if (!flash_txn_end ())
    return fail ("flash write abandoned");

  flash_dir_ent e{};
  e.magic        = kEntMagic;
  e.state        = 0xFFFFFFFFu;
  e.kind         = FK_APP;
  e.isa          = machine;
  e.name_hash    = name_hash_ci (filename);
  e.key_size     = flen;
  e.key_crc      = crc;
  e.key_build    = g_build_id;
  e.extent       = extent;
  e.extent_bytes = extent_bytes;
  e.data_blk     = h.data_blk;
  e.data_bytes   = data_mem;
  e.reserved[0]  = h.slot;
  unsigned      old_idx[4];
  flash_dir_ent old_ent[4];
  while (!dir_has_free () && (cache_evict_one () || libfile_evict_one () || unit_evict_one ()))
    {
    }
  const unsigned nold    = cache_same_name (filename, slot, e, old_idx, old_ent, 4u);
  unsigned       new_idx = 0u;
  e.generation           = s_dir_gen + 1u;
  e.crc                  = ent_crc (e);
  if (dir_add (e, old_idx, nold, &new_idx) != 0)
    return fail ("directory add failed"); /* the extent is orphaned and reusable */
  for (unsigned k = 0u; k < nold; ++k)
    cache_data_block_free (old_idx[k], old_ent[k]);
  s_blk_owned[new_idx] = true;
  shprintf ("  caching %s in flash (%lu KB code, %lu KB globals%s)\n", filename,
            static_cast<unsigned long> ((a.code_used + 1023u) >> 10),
            static_cast<unsigned long> ((data_mem + 1023u) >> 10),
            bound ? ", shared libraries of this slot" : "");

  if (cache_setup (slot, e, h, data_blk, nd, guest) != 0)
    {
      cache_unsetup (p);
      proc_free_sram (p);
      return 1;
    }
  return 0;
}

/* Start an app from its cache entry (cache_lookup reserved its globals
 * block). 0: ready; 1: fall back to the normal loader. */
static int __attribute__ ((noinline))
cache_start (unsigned slot, const char* filename, const cache_hit_t& hit,
             const app_needs_t& nd, bool guest)
{
  (void)filename;
  proc_slot_t*         p        = proc_at (slot);
  const flash_obj_hdr& h        = hit.hdr;
  uint8_t*             data_blk = reinterpret_cast<uint8_t*> (
      static_cast<uintptr_t> (kAppAreaBase + hit.ent.data_blk));

  if (!proc_take_sram (p, nd.heap, nd.stack))
    return 1; /* the globals block stays its entry's */
  /* The initial globals (the rest of the block is .bss). */
  if (h.data_bytes != 0u)
    std::memcpy (data_blk,
                 reinterpret_cast<const void*> (kAppStoreBase + hit.ent.extent + h.data_off),
                 h.data_bytes);
  if (h.data_bytes_mem > h.data_bytes)
    std::memset (data_blk + h.data_bytes, 0, h.data_bytes_mem - h.data_bytes);
  if (cache_setup (slot, hit.ent, h, data_blk, nd, guest) != 0)
    {
      cache_unsetup (p);
      proc_free_sram (p);
      return 1;
    }
  return 0;
}

/* The slot is given up: drop the app's unwind tables (registered by the
 * loader if the app has any). */
static void
elf_release (proc_slot_t* p)
{
  s_free_pid = static_cast<uint16_t> (p->pid);
  if (p->is_elf || p->code_blk)
    dl_exidx_unregister (p->code_base);
  if (p->lib_code_base != 0u)
    dl_exidx_unregister (p->lib_code_base);
  for (unsigned k = 0u; k < p->nux; ++k)
    dl_exidx_unregister (p->ux[k]);
  share_unref_all (p);
  p->nux           = 0u;
  p->lib_code_base = 0u;
  p->nlibs         = 0u;
  p->lib_hdr       = nullptr;
  if (p->code_paged)
    {
#if CODE_ARENA_PAGES > 0
      if (p->code_overlay_token != 0u)
        {
          code_backing_remove (p->code_overlay_token);
          p->code_overlay_token = 0u;
        }
      p->code_overlay_extent = 0u;
      if (p->code_backing_token != 0u)
        {
          code_backing_remove (p->code_backing_token);
          p->code_backing_token = 0u;
        }
      if (s_code_vm_ready && p->code_owner != 0u)
        {
          const uint32_t lock = tlb_port_lock ();
          (void)code_vmem_free_span (&s_code_vm, p->code_owner);
          tlb_port_unlock (lock);
        }
      p->code_owner = 0u;
#endif
      p->code_paged        = false;
      p->code_span_pages   = 0u;
      p->code_main_pages   = 0u;
      p->code_overlay_pages = 0u;
      p->code_overlay_used = 0u;
      p->code_rx_pages     = 0u;
      std::memset (p->code_fixed_map, 0, sizeof p->code_fixed_map);
    }
  blk_free (s_area, p->code_blk);
  p->code_blk = nullptr;
  /* A cached app's globals block is its entry's: it stays reserved. */
  p->globals_blk  = nullptr;
  p->globals_len  = 0u;
  p->from_flash   = false;
  p->flash_extent = 0u;
  p->is_elf       = false;
  /* Its SRAM: the regions its heap grew by, the block, and the second
   * thread's stack if it has one. */
#if ELF_NATIVE_RT
  app_eh_frames_drop (p); /* before its globals and libraries' are reused */
  {
    scheduler::kernel_critical_section scs;
    app_heap_drop (p);
  }
#endif
  blk_free (pool (), p->tstack);
  proc_free_sram (p);
  p->tstack   = nullptr;
  p->blk_len  = 0u;
  p->stack_lo = nullptr;
  p->stack_sz = 0u;
  p->heap_lo  = nullptr;
  p->heap_hi  = nullptr;
  s_free_pid  = 0u;
}

static void
run_array (uint32_t base, uint32_t count, bool reverse)
{
  const uint32_t* a = reinterpret_cast<const uint32_t*> (base);
  for (uint32_t i = 0u; i < count; ++i)
    {
      const uint32_t f = a[reverse ? count - 1u - i : i];
      if (f != 0u && f != 0xFFFFFFFFu)
        reinterpret_cast<void (*) (void)> (f) ();
    }
}

/* In the app's own thread, before the app's constructors: its libraries'
 * (a library after those it imports from) ... */
static void
lib_run_init (proc_slot_t* p)
{
  if (p->nlibs == 0u || p->lib_hdr == nullptr)
    return;
  const lib_hdr_t* h = p->lib_hdr;
  for (unsigned i = 0u; i < h->nlibs; ++i)
    run_array (h->rt[i].init_base, h->rt[i].init_count, false);
}

/* ... and their destructors after the app's, in reverse. */
static void
lib_run_fini (proc_slot_t* p)
{
  if (p->nlibs == 0u || p->lib_hdr == nullptr)
    return;
  const lib_hdr_t* h = p->lib_hdr;
  for (unsigned i = h->nlibs; i > 0u; --i)
    run_array (h->rt[i - 1u].fini_base, h->rt[i - 1u].fini_count, true);
}

/* In the app's own thread: constructors before app_entry ... */
static void
elf_run_init (proc_slot_t* p)
{
  const uint32_t* a = reinterpret_cast<const uint32_t*> (p->init_base);
  for (uint32_t i = 0u; i < p->init_count; ++i)
    if (a[i] != 0u && a[i] != 0xFFFFFFFFu)
      reinterpret_cast<void (*) (void)> (a[i]) ();
}

/* ... and destructors after it: the atexit list, then .fini_array, both in
 * reverse order. */
static void
elf_run_fini (proc_slot_t* p)
{
  /* The nodes stay: the heap goes with the process. */
  while (p->atx != nullptr)
    {
      proc_slot_t::atx_node* const n = p->atx;
      p->atx                         = n->next;
      n->fn (n->arg);
    }
  const uint32_t* a = reinterpret_cast<const uint32_t*> (p->fini_base);
  for (uint32_t i = p->fini_count; i > 0u; --i)
    if (a[i - 1u] != 0u && a[i - 1u] != 0xFFFFFFFFu)
      reinterpret_cast<void (*) (void)> (a[i - 1u]) ();
}

/* Dynamically allocate a PTY channel (1..kMaxAppTtys) the first time an app
 * writes to or reads from its terminal. Headless apps never allocate one! */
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
              char info[80];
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
 * Bidirectional UART0 RX Demuxer (Root ch 0 + per-app dynamic PTYs ch 1..8)
 *
 * Incoming wire format when g_mux_mode == true:
 *   - Plain bytes (outside \x1e...\x1f) -> Root Shell (ch 0)
 *   - `\x1eI<ch><bytes>\x1f`            -> App owning dynamic PTY <ch> (1..8)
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
      uint8_t next = static_cast<uint8_t> ((s_shell_rx_head + 1u) & (kRxRingSize - 1u));
      if (next != s_shell_rx_tail)
        {
          s_shell_rx[s_shell_rx_head] = b;
          s_shell_rx_head             = next;
        }
      return;
    }
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    {
      if (proc_at (i)->active && proc_at (i)->tty_ch == ch)
        {
          uint8_t next = static_cast<uint8_t> ((proc_at (i)->rx_head + 1u)
                                               & (kRxRingSize - 1u));
          if (next != proc_at (i)->rx_tail)
            {
              proc_at (i)->rx_buf[proc_at (i)->rx_head] = b;
              proc_at (i)->rx_head                    = next;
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
      else /* s_rx_state == 3u */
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

static proc_slot_t*
proc_by_name (const char* app_name)
{
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active && strcasecmp (proc_at (i)->name, app_name) == 0)
      return proc_at (i);
  return nullptr;
}

/* Scheduler check: two unpinned busy threads (no sleeping) must be spread
 * over both online CPUs by the µOS++ SMP scheduler. */
static volatile uint32_t s_spin_mask[2];
static uint8_t s_spin_stack[2][1024] __attribute__ ((aligned (8)));

static void*
spin_func (void* arg)
{
  unsigned i   = static_cast<unsigned> (reinterpret_cast<uintptr_t> (arg));
  auto     end = sysclock.now () + 40u;
  while (sysclock.now () < end)
    s_spin_mask[i] = s_spin_mask[i] | (1u << (port_cpu_id () & 1u));
  return nullptr;
}

static uint32_t
sched_spin_test (void)
{
  s_spin_mask[0] = 0u;
  s_spin_mask[1] = 0u;
  thread::attributes a0 = thread::initializer;
  a0.th_stack_address    = s_spin_stack[0];
  a0.th_stack_size_bytes = sizeof (s_spin_stack[0]);
  thread::attributes a1 = a0;
  a1.th_stack_address   = s_spin_stack[1];
  thread t0 ("spin0", spin_func, reinterpret_cast<void*> (0u), a0);
  thread t1 ("spin1", spin_func, reinterpret_cast<void*> (1u), a1);
  t0.join ();
  t1.join ();
  aprintf ("  sched: spin0 ran on CPU mask 0x%lx, spin1 on 0x%lx\n",
           static_cast<unsigned long> (s_spin_mask[0]),
           static_cast<unsigned long> (s_spin_mask[1]));
  return s_spin_mask[0] | s_spin_mask[1];
}

static void
proc_inject_rx_str (const char* app_name, const char* s)
{
  s_rx_mtx.lock ();
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    {
      if (proc_at (i)->active && strcasecmp (proc_at (i)->name, app_name) == 0)
        {
          for (const char* p = s; *p; ++p)
            {
              uint8_t next = static_cast<uint8_t> ((proc_at (i)->rx_head + 1u)
                                                   & (kRxRingSize - 1u));
              if (next != proc_at (i)->rx_tail)
                {
                  proc_at (i)->rx_buf[proc_at (i)->rx_head]
                      = static_cast<uint8_t> (*p);
                  proc_at (i)->rx_head = next;
                }
            }
          break;
        }
    }
  s_rx_mtx.unlock ();
}

/* -------------------------------------------------------------------------
 * Syscall table exposed to dynamically loaded PIC userland apps (unix_abi.h)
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
    {
      p->seen_cpu[cpu] = 1u;
      p->getcpu_n[cpu] = p->getcpu_n[cpu] + 1u;
    }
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

#if CODE_ARENA_PAGES > 0
static void code_evict_safe_point (proc_slot_t* p);
#define CODE_SAFE_POINT() code_evict_safe_point (current_proc ())
#else
#define CODE_SAFE_POINT() ((void)0)
#endif

static void
sys_yield (void)
{
  CODE_SAFE_POINT ();
  this_thread::yield ();
}

static void
sys_sleep_ms (uint32_t ms)
{
  CODE_SAFE_POINT ();
  sysclock.sleep_for (ms);
}

static int
sys_should_stop (void)
{
  proc_slot_t* p = current_proc ();
  CODE_SAFE_POINT ();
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
  (void)proc_ensure_tty_for (p); /* ensure dynamic PTY is open for input! */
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
  (void)current_proc_channel (); /* ensure dynamic PTY is open for input! */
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

/* Guard against passing a VRAM window pointer as the local SRAM buffer of
 * vread/vwrite (which would re-enter a page fault while holding SIO lock 31). */
static inline bool
buf_overlaps_vram (uint32_t addr, uint32_t len)
{
  if (len == 0u)
    return false;
  uint32_t end = addr + len - 1u;
  if (end < addr)
    return true;
  return (addr <= 0x6FFFFFFFu) && (end >= 0x60000000u);
}

/* Bulk VRAM <-> local buffer copies in the caller's own address space. */
static int
sys_vread (const void* va, void* dst, uint32_t len)
{
  proc_slot_t* p = current_proc ();
  if (!p || !dst)
    return -1;
  if (buf_overlaps_vram (
          static_cast<uint32_t> (reinterpret_cast<uintptr_t> (dst)), len))
    return -2;
  return tlb_read (&p->space,
                   static_cast<uint32_t> (reinterpret_cast<uintptr_t> (va)),
                   dst, len);
}

static int
sys_vwrite (void* va, const void* src, uint32_t len)
{
  proc_slot_t* p = current_proc ();
  if (!p || !src)
    return -1;
  if (buf_overlaps_vram (
          static_cast<uint32_t> (reinterpret_cast<uintptr_t> (src)), len))
    return -2;
  return tlb_write (&p->space,
                    static_cast<uint32_t> (reinterpret_cast<uintptr_t> (va)),
                    src, len);
}

static int sys_thread_create (upic_thread_fn fn, uint32_t arg);
static int sys_thread_join (int tid);

static const void* sys_flash_map (const char* name, uint32_t* size);
static void* sys_flash_mmap (const char* name, uint32_t* size);
static void* sys_flash_mmap_rw (const char* name, uint32_t* size);
static void* sys_overlay_load (const char* name);

#if CODE_ARENA_PAGES > 0
static void* paged_overlay_load (proc_slot_t* p, const char* filename);
#endif

extern const unix_api_t g_unix_api = {
  sys_puts,          sys_put_hex,    sys_put_dec,    sys_mmap,
  sys_munmap,        sys_mprotect,   sys_vmalloc,    sys_vfree,
  sys_getpid,        sys_getcpu,     sys_getasid,    sys_cycles,
  sys_write_file,    sys_read_file,  sys_yield,      sys_thread_create,
  sys_thread_join,   sys_sleep_ms,   sys_should_stop, sys_shm_open,
  sys_shm_close,     sys_shm_unlink, sys_getc,       sys_getc_nonblock,
  sys_atomic_add,     sys_vread,      sys_vwrite,
  sys_flash_map,      sys_flash_mmap, sys_flash_mmap_rw, sys_overlay_load
};

/* -------------------------------------------------------------------------
 * Process & worker thread trampolines (unpinned SMP across Core 0 + Core 1)
 * ------------------------------------------------------------------------- */

static void*
worker_trampoline (void* arg)
{
  proc_slot_t* p = static_cast<proc_slot_t*> (arg);
  while (!p->worker_ready)
    this_thread::yield ();

  p->seen_cpu[port_cpu_id () & 1u] = 1u;
  cpu_sync_i ();

  int rc                           = p->worker_fn (&g_unix_api, p->worker_arg);
  p->seen_cpu[port_cpu_id () & 1u] = 1u;
  p->worker_rc                     = rc;
  cpu_mb ();
  p->worker_done = true;
  return nullptr;
}

static int
sys_thread_create (upic_thread_fn fn, uint32_t arg)
{
  proc_slot_t* p = current_proc ();
  if (!p || !fn || p->worker_active)
    return -1;
  /* Its stack: a pool block of what the app declared (or the default). */
  if (p->tstack == nullptr)
    p->tstack = pool_take (p->tstack_sz); /* placed by size */
  if (p->tstack == nullptr)
    return -1;

  p->worker_fn     = fn;
  p->worker_arg    = arg;
  p->worker_ready  = false;
  p->worker_done   = false;
  p->worker_rc     = 0;
  p->worker_active = true;

  thread::attributes attr = thread::initializer;
  attr.th_stack_address    = p->tstack;
  attr.th_stack_size_bytes = p->tstack_sz;
  {
    os_alloc_scope oas; /* the OS's object, in the app's thread */
    p->th[1] = new thread ("upic-w", worker_trampoline, p, attr);
  }
  if (p->th[1] == nullptr
      || tlb_uos_bind_thread (p->th[1], &p->space) != TLB_OK)
    {
      delete p->th[1];
      p->th[1]         = nullptr;
      p->worker_active = false;
      blk_free (pool (), p->tstack);
      p->tstack = nullptr;
      return -1;
    }
  cpu_mb ();
  p->worker_ready = true;
  kick_other_cpu ();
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
  memstat_tstack (p);
  s_free_pid = static_cast<uint16_t> (p->pid);
  blk_free (pool (), p->tstack);
  s_free_pid = 0u;
  p->tstack = nullptr;
  return rc;
}

static void*
proc_trampoline (void* arg)
{
  proc_slot_t* p = static_cast<proc_slot_t*> (arg);

  /* Wait until kernel has bound private ASID space (unpinned: any core!). */
  while (!p->ready)
    this_thread::yield ();

  p->seen_cpu[port_cpu_id () & 1u] = 1u;

  /* Synchronize instruction stream before jumping into dynamically loaded SRAM code! */
  cpu_sync_i ();

  uintptr_t     entry_addr = p->code_base + p->entry_off;
  upic_entry_fn entry      = reinterpret_cast<upic_entry_fn> (entry_addr | ENTRY_ISA_BIT);

  if (p->is_elf)
    {
      lib_run_init (p); /* its libraries' constructors, then its own, */
      elf_run_init (p); /* in the app's own thread */
    }
  int rc = entry (&g_unix_api, p->arg);
  if (p->is_elf)
    {
      elf_run_fini (p); /* global destructors, then its libraries' */
      lib_run_fini (p);
    }
#if ELF_NATIVE_RT
  if (p->is_elf && !p->is_guest)
    uos_proc_end (p); /* the threads and timers it left (µOS++ API) */
#endif
  p->seen_cpu[port_cpu_id () & 1u] = 1u;
  p->exit_code                     = rc;
  p->t_run1                        = static_cast<uint32_t> (sysclock.now ());
  cpu_mb ();
  p->done = true;
  return nullptr;
}

/* -------------------------------------------------------------------------
 * Dynamic Heterogeneous Core 1 Auto-Switcher (native ISA <-> guest ISA)
 *
 *   - Default: both cores run the root's ISA as µOS++ SMP (ARCHSEL_NATIVE).
 *   - On exec/spawn of a guest-ISA app (a RISC-V .ELF on the ARM root, an
 *     ARM .ELF on the RISC-V root):
 *       1. Take Core 1 out of scheduling (cpu_online (1, false)); no thread
 *          is pinned, Core 0 runs them all from the shared ready list.
 *       2. Copy the guest supervisor (rv_sup / arm_sup), set ARCHSEL_GUEST.
 *       3. Pulse PSM_FRCE_OFF.PROC1 & launch Core 1 via the bootrom FIFO.
 *   - When the last guest app exits or is killed:
 *       1. Halt the guest supervisor, relaunch Core 1 as a native µOS++ CPU.
 *       2. cpu_online (1, true): Core 1 schedules threads again.
 * ------------------------------------------------------------------------- */

#if ROOT_RV
/* Reset Core 1 and run the bootrom launch handshake from a Hazard3 Core 0
 * (raw SIO FIFO; h3_unblock() wakes a core parked in the bootrom). */
static void
launch_core1_raw (uint32_t vec_or_mtvec, uint32_t sp, uint32_t entry)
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

  const uint32_t seq[6] = { 0u, 0u, 1u, vec_or_mtvec, sp, entry };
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
#else
static void
launch_core1_raw (uint32_t vec_or_mtvec, uint32_t sp, uint32_t entry)
{
  constexpr uint32_t kPsmFrceOff      = rp2350::PSM_BASE + 0x04u;
  constexpr uint32_t kPsmFrceOffProc1 = 1u << 24;

  const uint32_t cmd_seq[6] = { 0u, 0u, 1u, vec_or_mtvec, sp, entry };

  rp2350::reg (kPsmFrceOff) |= kPsmFrceOffProc1;
  while ((rp2350::reg (kPsmFrceOff) & kPsmFrceOffProc1) == 0u)
    {
    }
  rp2350::reg (kPsmFrceOff) &= ~kPsmFrceOffProc1;

  while (multicore::fifo_read_valid ())
    {
      volatile uint32_t sink = rp2350::reg (rp2350::SIO_FIFO_RD);
      (void)sink;
    }

  volatile uint32_t guard = 0u;
  while (!multicore::fifo_read_valid ())
    {
      uint32_t g = guard + 1u;
      guard      = g;
      if (g > 2000000u)
        break;
    }
  if (multicore::fifo_read_valid ())
    {
      volatile uint32_t sink = rp2350::reg (rp2350::SIO_FIFO_RD);
      (void)sink;
    }

  unsigned seq = 0u;
  do
    {
      uint32_t cmd = cmd_seq[seq];
      if (cmd == 0u)
        {
          while (multicore::fifo_read_valid ())
            {
              volatile uint32_t sink = rp2350::reg (rp2350::SIO_FIFO_RD);
              (void)sink;
            }
          __asm__ volatile ("sev");
        }
      multicore::fifo_push (cmd);
      uint32_t resp = multicore::fifo_pop ();
      seq           = (cmd == resp) ? (seq + 1u) : 0u;
    }
  while (seq < 6u);
}
#endif

static int
core1_enter_guest (void)
{
  if (g_core1_is_guest)
    return 0;

  /* 1. Take Core 1 out of scheduling (no thread is pinned: all keep
   *    AFF=0+1). Its current thread goes back to the shared ready list and
   *    Core 0 runs everything until Core 1 is native again. */
  os::rtos::scheduler::cpu_online (1u, false);

  /* We may be the thread Core 1 is running: yielding there hands us over. */
  while (port_cpu_id () != 0u)
    this_thread::yield ();

  /* Kick Core 1 until it has dropped to its idle thread. */
  port_smp_ipi (1u);
  for (unsigned ms = 0u;
       ms < 40u
       && os::rtos::scheduler::current_thread_[1]
              != os::rtos::scheduler::os_idle_thread_core[1];
       ++ms)
    {
      port_smp_ipi (1u);
      sysclock.sleep_for (1);
    }
  if (os::rtos::scheduler::current_thread_[1]
      != os::rtos::scheduler::os_idle_thread_core[1])
    {
      shprintf ("  [hetero] ERROR: Core 1 did not leave the scheduler\n");
      os::rtos::scheduler::cpu_online (1u, true);
      return -1;
    }

#if !ROOT_RV
  /* 2. Disable Core 0 SIO FIFO IRQ (the ARM port's IPI) while the SIO FIFO
   *    runs the bootrom launch. The RISC-V port's IPI is the CLINT msip. */
  NVIC_DisableIRQ (SIO_IRQ_FIFO_IRQn);
#endif

  /* 3. Install the guest supervisor & clear the mailbox. */
  std::memcpy (reinterpret_cast<void*> (GUEST_SUP_BASE), GUEST_SUP_BIN,
               sizeof (GUEST_SUP_BIN));
  std::memset (GUEST_BRIDGE, 0, sizeof (rv_bridge_t));

  /* 4. ARCHSEL: Core 0 stays native, Core 1 becomes the guest ISA. */
  constexpr uint32_t kOtpArchsel = 0x40120158u;
  rp2350::reg (kOtpArchsel)      = ARCHSEL_GUEST;
  cpu_sync_i ();

  /* 5. Reset Core 1 and launch the guest supervisor. */
#if ROOT_RV
  uint32_t arm_entry = 0u; /* arm_sup vector table: [0]=SP, [1]=Reset|1 */
  std::memcpy (&arm_entry, GUEST_SUP_BIN + 4u, 4u);
  launch_core1_raw (GUEST_SUP_BASE, RV_SUP_STACK_TOP, arm_entry);
#else
  launch_core1_raw (RV_SUP_BASE, RV_SUP_STACK_TOP, RV_SUP_ENTRY);
#endif

  for (unsigned ms = 0u; ms < 50u; ++ms)
    {
      if (GUEST_BRIDGE->sup_alive == GUEST_SUP_MAGIC)
        break;
      sysclock.sleep_for (1);
    }

  if (GUEST_BRIDGE->sup_alive != GUEST_SUP_MAGIC)
    {
      shprintf ("  [hetero] ERROR: Core 1 " GUEST_CPU " supervisor did not boot!\n");
      relaunch_core1_native ();
      os::rtos::scheduler::cpu_online (1u, true);
      port_smp_ipi (1u);
      return -1;
    }

  g_core1_is_guest = true;
  g_guest_switches++;
  shprintf ("  [hetero] Core 1 switched: " NATIVE_CPU " -> " GUEST_CPU " (ARCHSEL=0x%lx)\n",
            static_cast<unsigned long> (rp2350::reg (0x4012015Cu) & 3u));
  return 0;
}

static void
core1_leave_guest (void)
{
  if (!g_core1_is_guest)
    return;

  uint32_t guest_faults = GUEST_BRIDGE->fault_count;
  uint32_t bad_mc       = GUEST_BRIDGE->bad_mcause;
  if (bad_mc != 0u)
    shprintf ("  [hetero] WARNING: " GUEST_ARCH " guest unhandled fault cause=0x%lx pc=0x%08lx "
              "va=0x%08lx insn=0x%08lx\n",
              static_cast<unsigned long> (bad_mc),
              static_cast<unsigned long> (GUEST_BRIDGE->bad_mepc),
              static_cast<unsigned long> (GUEST_BRIDGE->bad_va),
              static_cast<unsigned long> (GUEST_BRIDGE->bad_insn));

  GUEST_BRIDGE->sup_halted   = 0u;
  GUEST_BRIDGE->sup_halt_req = 1u;
  cpu_mb ();
  for (unsigned ms = 0u; ms < 30u; ++ms)
    {
      if (GUEST_BRIDGE->sup_halted != 0u)
        break;
      sysclock.sleep_for (1);
    }

  g_core1_is_guest = false;
  relaunch_core1_native ();

  /* Core 1 is a native µOS++ CPU again: back into scheduling. */
  os::rtos::scheduler::cpu_online (1u, true);
  port_smp_ipi (1u);

  g_guest_switches++;
  shprintf ("  [hetero] Core 1 restored: " GUEST_CPU " -> " NATIVE_CPU " SMP "
            "(ARCHSEL=0x%lx, guest_traps=%lu)\n",
            static_cast<unsigned long> (rp2350::reg (0x4012015Cu) & 3u),
            static_cast<unsigned long> (guest_faults));
}

static bool flash_data_find (const char* name, uint32_t* addr, uint32_t* size);
static void* flash_mmap_for (proc_slot_t* p, const char* name, uint32_t* size,
                             bool writable);

static proc_slot_t*
proc_for_guest_task (unsigned task)
{
  if (task >= RV_MAX_TASKS)
    return nullptr;
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active && proc_at (i)->is_guest
        && proc_at (i)->guest_task == task)
      return proc_at (i);
  return nullptr;
}

/* Core 0 RPC proxy thread servicing the Core 1 guest's syscalls & VRAM traps. */
static void*
guest_proxy_func (void*)
{
  for (;;)
    {
      if (!g_core1_is_guest)
        {
          sysclock.sleep_for (10);
          continue;
        }

      rv_bridge_t* b = GUEST_BRIDGE;

      /* Harvest completed RISC-V tasks so wait()/kill()/reap see p->done! */
      for (unsigned i = 0u; i < kMaxProcSlots; ++i)
        {
          proc_slot_t* gp = proc_at (i);
          if (gp->active && gp->is_guest && !gp->done
              && gp->guest_task < RV_MAX_TASKS
              && b->tasks[gp->guest_task].state == RV_TASK_DONE)
            {
              gp->exit_code = b->tasks[gp->guest_task].exit_code;
              gp->t_run1    = static_cast<uint32_t> (sysclock.now ());
              cpu_mb ();
              gp->done = true;
            }
        }

      /* Service up to 16 RPCs per burst, then yield so Core 0 ARM apps share CPU! */
      for (unsigned burst = 0u; burst < 16u && g_core1_is_guest; ++burst)
        {
          uint32_t req = b->rpc_req_seq;
          if (req == b->rpc_ack_seq)
            break;
          cpu_mb ();

          unsigned     slot = b->rpc_slot;
          proc_slot_t* p    = proc_for_guest_task (slot);
          int32_t      ret  = -1;
          uint32_t     out  = 0u;
#if CODE_ARENA_PAGES > 0
          /* The guest task is blocked until this RPC is answered. */
          code_evict_safe_point (p);
#endif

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
                    for (unsigned v = 0u; v < p->space.vma_hw; ++v)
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
                case RV_RPC_HEAP_GROW:
                  {
                    /* The guest's heap is full: one more region, as a
                     * native app's heap grows (twice the previous one, at
                     * least what it needs; the pool, then the PSRAM heap
                     * area). Kept until the process ends (app_heap_drop). */
                    out = 0u;
                    ret = -1;
                    scheduler::kernel_critical_section scs;
                    const uint32_t need = (b->rpc_a0 + 7u) & ~7u;
                    if (p->nxheap < kHeapGrowRegions && b->rpc_a0 <= (16u << 20))
                      {
                        uint32_t len = kHeapGrowMin << p->nxheap;
                        if (len < need)
                          len = need;
                        blk_area_t* area = nullptr;
                        uint8_t*    blk  = heap_grow_take (len, need, &len, &area);
                        if (blk != nullptr)
                          {
                            len                   = len & ~7u;
                            p->xheap[p->nxheap++] = proc_slot_t::heap_rgn_t{ blk, blk + len, area };
                            out = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (blk));
                            ret = static_cast<int32_t> (len);
                            g_guest_heap_grows++;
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
                case RV_RPC_VMEM_LR: /* ARM guest LDREX on the VRAM window */
                  {
                    uint32_t val = 0u;
                    ret = tlb_space_lr (&p->space, 1u, b->rpc_a0, &val);
                    out = val;
                    break;
                  }
                case RV_RPC_VREAD: /* guest bulk copy VRAM -> its SRAM buffer */
                  if (b->rpc_a1 == 0u || buf_overlaps_vram (b->rpc_a1, b->rpc_a2))
                    ret = -2;
                  else
                    ret = tlb_read (&p->space, b->rpc_a0,
                                    reinterpret_cast<void*> (
                                        static_cast<uintptr_t> (b->rpc_a1)),
                                    b->rpc_a2);
                  break;
                case RV_RPC_VWRITE: /* guest bulk copy its SRAM buffer -> VRAM */
                  if (b->rpc_a1 == 0u || buf_overlaps_vram (b->rpc_a1, b->rpc_a2))
                    ret = -2;
                  else
                    ret = tlb_write (&p->space, b->rpc_a0,
                                     reinterpret_cast<const void*> (
                                         static_cast<uintptr_t> (b->rpc_a1)),
                                     b->rpc_a2);
                  break;
                case RV_RPC_VMEM_SC: /* ARM guest STREX on the VRAM window */
                  {
                    uint32_t st = 1u;
                    ret = tlb_space_sc (&p->space, 1u, b->rpc_a0, b->rpc_a1, &st);
                    out = st;
                    break;
                  }
                case RV_RPC_FLASH_MAP:
                  {
                    const char* nm = reinterpret_cast<const char*> (
                        static_cast<uintptr_t> (b->rpc_a0));
                    uint32_t addr = 0u, sz = 0u;
                    if (flash_data_find (nm, &addr, &sz))
                      {
                        out = addr;
                        ret = static_cast<int32_t> (sz);
                      }
                    break;
                  }
                case RV_RPC_FLASH_MMAP:
                  {
                    const char* nm = reinterpret_cast<const char*> (
                        static_cast<uintptr_t> (b->rpc_a0));
                    uint32_t sz = 0u;
                    void*    r  = flash_mmap_for (p, nm, &sz, b->rpc_a1 == 1u);
                    if (r != nullptr)
                      {
                        out = static_cast<uint32_t> (
                            reinterpret_cast<uintptr_t> (r));
                        ret = static_cast<int32_t> (sz);
                      }
                    break;
                  }
                case RV_RPC_CODE_FAULT:
                  {
#if CODE_ARENA_PAGES > 0
                    ret = code_handle_fault_pc (
                              static_cast<uintptr_t> (b->rpc_a0))
                              != 0
                              ? 1
                              : 0;
#else
                    ret = 0;
#endif
                    break;
                  }
                case RV_RPC_OVERLAY_LOAD:
                  {
#if CODE_ARENA_PAGES > 0
                    const char* nm = reinterpret_cast<const char*> (
                        static_cast<uintptr_t> (b->rpc_a0));
                    void* ep = paged_overlay_load (p, nm);
                    out      = static_cast<uint32_t> (
                        reinterpret_cast<uintptr_t> (ep));
                    ret      = ep != nullptr ? 0 : -1;
#else
                    out = 0u;
                    ret = -1;
#endif
                    break;
                  }
                default:
                  ret = -1;
                  break;
                }
            }

          b->rpc_ret = ret;
          b->rpc_out = out;
          cpu_mb ();
          b->rpc_ack_seq = req;
        }

      this_thread::yield ();
    }
  return nullptr;
}

#if CODE_ARENA_PAGES > 0

/* ---- Flash-backed persistent paged apps ----------------------------------
 * The linked page images live in a Flash app-store FK_APP extent, linked
 * once for the cached arena code_base (code_vmem_alloc_span_at() reuses that
 * exact span). The initial globals image lives in the fixed PSRAM Cache Data
 * block recorded by the entry, like a normal cached app; the process SRAM
 * pool holds only heap and stack. Page-ins read Flash -> s_code_stage (SRAM)
 * -> cached PSRAM arena. */
static int __attribute__ ((noinline))
paged_finish_slot (proc_slot_t* p, unsigned slot, const char* filename,
                   uint32_t flen, const app_needs_t& nd, uintptr_t arena_base,
                   uint32_t token, uint32_t extent, const flash_obj_hdr& h,
                   const paged_layout_t& pl, bool copy_data, bool guest)
{
  const uint16_t owner = static_cast<uint16_t> (slot + 1u);
  auto           fail_cleanup = [&] () -> int {
    code_backing_remove (token);
    if (s_code_vm_ready)
      {
        const uint32_t lk = tlb_port_lock ();
        (void)code_vmem_free_span (&s_code_vm, owner);
        tlb_port_unlock (lk);
      }
    proc_free_sram (p);
    return -3;
  };
  if (h.data_blk < kCodeAreaBytes || h.data_bytes_mem == 0u
      || h.data_bytes > h.data_bytes_mem
      || uint64_t (h.data_blk) + h.data_bytes_mem > kAppAreaBytes)
    {
      shprintf ("exec: '%s': bad paged globals block in the store\n", filename);
      return fail_cleanup ();
    }
  uint8_t* const data_blk
      = reinterpret_cast<uint8_t*> (static_cast<uintptr_t> (kAppAreaBase + h.data_blk));
  if (copy_data)
    {
      std::memset (data_blk, 0, h.data_bytes_mem);
      if (h.data_bytes != 0u)
        std::memcpy (data_blk,
                     reinterpret_cast<const void*> (kAppStoreBase + extent + h.data_off),
                     h.data_bytes);
    }
  /* Fixed non-executable pages are copied into the arena and marked
   * resident; RX pages stay trap stubs and page in from Flash on first
   * fetch. The staging buffer is shared with the page-fault path, so hold
   * the same global lock while it (and the page table update) is in use. */
  for (uint32_t pg = 0u; pg < pl.span_pages; ++pg)
    {
      if (!paged_map_get (pl, pg))
        continue;
      const uint32_t lk = tlb_port_lock ();
      const bool     io_ok
          = code_vm_read_page (nullptr, token + pg, s_code_stage) == 0
            && code_vm_install_page (
                   nullptr,
                   arena_base + static_cast<uintptr_t> (pg) * CODE_VMEM_PAGE_SIZE,
                   s_code_stage, CODE_VMEM_PAGE_SIZE)
                   == 0;
      const int mr = io_ok ? code_vmem_mark_resident (&s_code_vm, owner, pg)
                           : CODE_VMEM_E_IO;
      tlb_port_unlock (lk);
      if (!io_ok || mr != CODE_VMEM_OK)
        return fail_cleanup ();
    }
  p->is_guest           = guest;
  p->code_blk           = nullptr;
  p->code_base          = static_cast<uint32_t> (arena_base);
  p->code_paged         = true;
  p->code_owner         = owner;
  p->code_span_pages    = static_cast<uint16_t> (pl.span_pages + nd.overlay_pages);
  p->code_main_pages    = static_cast<uint16_t> (pl.span_pages);
  p->code_overlay_pages = static_cast<uint16_t> (nd.overlay_pages);
  p->code_overlay_used  = 0u;
  p->code_backing_token = token;
  p->code_overlay_token = 0u;
  p->code_overlay_extent = 0u;
  p->code_rx_pages      = static_cast<uint16_t> (pl.rx_pages);
  std::memcpy (p->code_fixed_map, pl.fixed_map, sizeof p->code_fixed_map);
  for (uint32_t pg = pl.span_pages; pg < pl.span_pages + nd.overlay_pages; ++pg)
    p->code_fixed_map[pg >> 3] &= (uint8_t) ~(1u << (pg & 7u));
  p->entry_off          = h.entry_off;
  p->code_len           = flen;
  p->init_base          = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (data_blk))
                 + h.app_init_off;
  p->init_count         = h.app_init_count;
  p->fini_base          = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (data_blk))
                 + h.app_fini_off;
  p->fini_count         = h.app_fini_count;
  p->globals_blk        = data_blk;
  p->globals_len        = h.data_bytes_mem;
  p->from_flash         = true;
  p->flash_extent       = extent;
  p->lib_code_base      = 0u;
  p->lib_hdr            = nullptr;
  p->nlibs              = 0u;
  p->nux                = 0u;
  p->stack_sz           = nd.stack;
  p->stack_lo           = p->stack_blk ? p->stack_blk : p->blk + nd.heap;
  p->tstack_sz          = nd.thread_stack;
  p->is_elf             = true;
  if (!guest)
    {
#if ELF_NATIVE_RT
      app_heap_init (p, p->blk, p->blk + nd.heap);
#else
      p->heap_lo = p->blk;
      p->heap_hi = p->blk + nd.heap;
#endif
    }
  else
    {
      p->heap_lo = p->blk;
      p->heap_hi = p->blk + nd.heap;
    }
  cache_set_unix_sys (data_blk, h.unix_sys_off, h.has_unix_sys != 0u, guest);
  if (h.app_exidx_count != 0u && h.app_exidx_off != 0u)
    dl_exidx_register (static_cast<uint32_t> (arena_base), h.code_bytes,
                       static_cast<uint32_t> (arena_base) + h.app_exidx_off,
                       static_cast<int> (h.app_exidx_count));
  return 0;
}

/* Try the persistent Flash-backed copy first: 0 = ready, 2 = its fixed
 * arena span is busy/incompatible, negative = error. */
static int __attribute__ ((noinline))
paged_start_cached (unsigned slot, const char* filename, uint32_t flen,
                    const app_needs_t& nd, const paged_layout_t& pl,
                    bool guest, const flash_dir_ent& e,
                    const flash_obj_hdr& h)
{
  if (h.overlay != 0u || h.overlay_pages != nd.overlay_pages
      || h.span_pages != pl.span_pages
      || h.span_pages + h.overlay_pages > CODE_ARENA_PAGES
      || h.code_base < CODE_ARENA_BASE
      || h.code_base + uint64_t (h.span_pages + h.overlay_pages) * CODE_VMEM_PAGE_SIZE
             > uint64_t (CODE_ARENA_BASE) + uint64_t (CODE_ARENA_KB) * 1024u
      || h.rx_pages != pl.rx_pages
      || h.page_crc_count != h.span_pages
      || uint64_t (h.code_off) + uint64_t (h.span_pages) * CODE_VMEM_PAGE_SIZE
             > e.extent_bytes
      || uint64_t (h.data_off) + h.data_bytes > e.extent_bytes
      || uint64_t (h.page_crc_off) + uint64_t (h.page_crc_count) * 4u
             > e.extent_bytes)
    return 2;
  proc_slot_t* const p     = proc_at (slot);
  const uint16_t     owner = static_cast<uint16_t> (slot + 1u);
  const uint32_t     total_pages = h.span_pages + h.overlay_pages;
  const uint32_t     token = code_backing_add_flash (total_pages, h.span_pages);
  if (token == 0u)
    return -2;
  uintptr_t arena_base = 0u;
  uint32_t  lk         = tlb_port_lock ();
  const uint8_t isa    = guest
                             ? (ROOT_RV ? CODE_VMEM_ISA_ARM : CODE_VMEM_ISA_RISCV)
                             : (ROOT_RV ? CODE_VMEM_ISA_RISCV : CODE_VMEM_ISA_ARM);
  const int arc        = code_vmem_alloc_span_at_isa (
      &s_code_vm, owner, h.code_base, total_pages, token, isa, &arena_base);
  tlb_port_unlock (lk);
  if (arc == CODE_VMEM_E_NOSPACE)
    {
      code_backing_remove (token);
      return 2;
    }
  if (arc != CODE_VMEM_OK)
    {
      code_backing_remove (token);
      shprintf ("exec: '%s': cached paged span rejected (%d)\n", filename, arc);
      return -3;
    }
  code_backing_set_flash (token, e.extent + h.code_off,
                          e.extent + h.page_crc_off);
  if (!proc_take_sram (p, nd.heap, nd.stack))
    {
      code_backing_remove (token);
      lk = tlb_port_lock ();
      (void)code_vmem_free_span (&s_code_vm, owner);
      tlb_port_unlock (lk);
      shprintf ("exec: '%s' needs %u bytes of SRAM (heap %u, stack %u)\n", filename,
                static_cast<unsigned> (nd.heap + nd.stack),
                static_cast<unsigned> (nd.heap), static_cast<unsigned> (nd.stack));
      return -3;
    }
  return paged_finish_slot (p, slot, filename, flen, nd, arena_base, token,
                            e.extent, h, pl, true, guest);
}

/* First run of a paged app: stream-link it from the FAT byte source into a
 * new Flash extent (no whole-file RAM copy), persist the initial globals
 * image too, add the directory entry, then start it from its Flash backing.
 * Returns 0 ready, 1 fall back to the RAM path, negative error. */
static int __attribute__ ((noinline))
paged_flash_spawn (unsigned slot, const char* filename, loader::byte_source* src,
                   uint32_t flen, uint32_t crc, uint16_t machine,
                   const app_needs_t& nd, bool guest)
{
  if (!s_flash_ready || s_dir_copy < 0)
    return 1;
  if (nd.code_overlay)
    {
      shprintf ("exec: '%s': is an overlay image (load it with sys_overlay_load, "
                "not exec)\n", filename);
      return -3;
    }
  paged_layout_t pl{};
  if (paged_elf_layout (elf_view (src), &pl) != 0)
    {
      shprintf ("exec: '%s': UNIX_CODE_PAGED needs page-separated .text/.rodata "
                "and no libraries\n",
                filename);
      return -3;
    }
  if (nd.overlay_pages > CODE_ARENA_PAGES - pl.span_pages)
    {
      shprintf ("exec: '%s': %u main pages + %lu overlay-window pages exceed "
                "the %u-page code arena\n",
                filename, static_cast<unsigned> (pl.span_pages),
                static_cast<unsigned long> (nd.overlay_pages),
                static_cast<unsigned> (CODE_ARENA_PAGES));
      return -3;
    }
  const uint32_t total_pages = pl.span_pages + nd.overlay_pages;
  const uint32_t nh = name_hash_ci (filename);
  /* Persistent Flash-backed copy already linked for a fixed arena span? */
  {
    pool_tmp<flash_obj_hdr> htp;
    if (htp.p == nullptr)
      return 1;
    flash_obj_hdr& h = *htp.p;
    for (unsigned i = 1u; i < kFlashDirEntries; ++i)
      {
        flash_dir_ent e;
        std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
        if (!ent_valid (e) || e.kind != FK_APP || e.isa != machine
            || e.key_size != flen || e.key_crc != crc || e.key_build != g_build_id
            || e.name_hash != nh)
          continue;
        if (!obj_read (e, &h) || h.paged == 0u || h.overlay != 0u
            || h.span_pages != pl.span_pages
            || h.overlay_pages != nd.overlay_pages
            || h.rx_pages != pl.rx_pages || strcasecmp (h.name, filename) != 0)
          continue;
        if (extent_running (e) || !s_blk_owned[i])
          continue;
        const int sr = paged_start_cached (slot, filename, flen, nd, pl,
                                           guest, e, h);
        if (sr == 0)
          return 0;
        if (sr < 0)
          return sr;
      }
  }

  /* No usable persistent entry: measure and stream-link directly into a new
   * extent. The code base is the dynamically allocated arena span; the
   * initial globals block is a fixed PSRAM Cache Data block like a cached
   * app's. */
  loader::byte_source* srcs[1] = { src };
  reloc::stream_layout sl{};
  if (reloc::measure_split_set_no_init (
          std::span<loader::byte_source* const> (srcs, 1u), sl)
      != loader::error::OK)
    {
      shprintf ("exec: '%s': paged measure failed\n", filename);
      return -3;
    }
  const uint64_t span_bytes = uint64_t (pl.span_pages) * CODE_VMEM_PAGE_SIZE;
  if (slot >= kMaxProcSlots || sl.code_bytes > span_bytes)
    {
      shprintf ("exec: '%s': paged code does not fit its %lu-page span\n", filename,
                static_cast<unsigned long> (pl.span_pages));
      return -3;
    }
  uint32_t data_mem = (sl.data_bytes + kPoolAlign - 1u) & ~(kPoolAlign - 1u);
  if (data_mem == 0u)
    data_mem = kAppAreaAlign;
  proc_slot_t* const p = proc_at (slot);
  if (!proc_take_sram (p, nd.heap, nd.stack))
    {
      shprintf ("exec: '%s' needs %u bytes of SRAM (heap %u, stack %u)\n", filename,
                static_cast<unsigned> (nd.heap + nd.stack),
                static_cast<unsigned> (nd.heap), static_cast<unsigned> (nd.stack));
      return -3;
    }
  uint8_t* data_blk = blk_alloc (s_cdata, data_mem);
  while (data_blk == nullptr && cache_evict_one ())
    data_blk = blk_alloc (s_cdata, data_mem);
  if (data_blk == nullptr)
    {
      proc_free_sram (p);
      shprintf ("exec: '%s': no free Cache Data block for its %lu globals\n", filename,
                static_cast<unsigned long> (data_mem));
      return 1;
    }
  const uint32_t data_blk_addr
      = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (data_blk));
  const uint16_t owner = static_cast<uint16_t> (slot + 1u);
  const uint32_t token = code_backing_add_flash (total_pages, pl.span_pages);
  if (token == 0u)
    {
      blk_free (s_cdata, data_blk);
      proc_free_sram (p);
      return -2;
    }
  uintptr_t arena_base = 0u;
  uint32_t  lk         = tlb_port_lock ();
  const uint8_t isa    = guest
                             ? (ROOT_RV ? CODE_VMEM_ISA_ARM : CODE_VMEM_ISA_RISCV)
                             : (ROOT_RV ? CODE_VMEM_ISA_RISCV : CODE_VMEM_ISA_ARM);
  const int arc        = code_vmem_alloc_span_isa (&s_code_vm, owner, total_pages,
                                                   token, isa, &arena_base);
  tlb_port_unlock (lk);
  if (arc != CODE_VMEM_OK)
    {
      code_backing_remove (token);
      blk_free (s_cdata, data_blk);
      proc_free_sram (p);
      shprintf ("exec: '%s': code arena has no %u-page span (%d)\n", filename,
                static_cast<unsigned> (pl.span_pages), arc);
      return -2;
    }
  auto drop_all = [&] () {
    lk = tlb_port_lock ();
    (void)code_vmem_free_span (&s_code_vm, owner);
    tlb_port_unlock (lk);
    code_backing_remove (token);
    blk_free (s_cdata, data_blk);
    proc_free_sram (p);
  };
  const uint32_t code_off  = MU_FLASH_SECTOR;
  const uint32_t code_span = static_cast<uint32_t> (span_bytes);
  const uint32_t data_off
      = (code_off + code_span + MU_FLASH_SECTOR - 1u) & ~(MU_FLASH_SECTOR - 1u);
  const uint32_t data_span
      = (data_mem + MU_FLASH_SECTOR - 1u) & ~(MU_FLASH_SECTOR - 1u);
  const uint32_t page_crc_off = data_off + data_span;
  const uint32_t page_crc_bytes = pl.span_pages * 4u;
  const uint32_t page_crc_span
      = (page_crc_bytes + MU_FLASH_SECTOR - 1u) & ~(MU_FLASH_SECTOR - 1u);
  const uint32_t extent_bytes = page_crc_off + page_crc_span;
  uint32_t extent = 0u;
  if (extent_alloc (extent_bytes, &extent) != 0)
    {
      drop_all ();
      shprintf ("exec: '%s': no free Flash extent for %lu paged pages\n", filename,
                static_cast<unsigned long> (pl.span_pages));
      return 1;
    }
  code_backing_set_flash (token, extent + code_off,
                          extent + page_crc_off);
  std::memset (data_blk, 0, data_mem);

  const uint32_t scratch_bytes = 4096u + 8u;
  const uint64_t exidx64       = uint64_t (sl.exidx_entries) * 8u;
  if (exidx64 > 0xffffffffu || sl.exidx_entries > 0xffffffffu / 8u)
    {
      drop_all ();
      return -3;
    }
  const uint32_t exidx_bytes = static_cast<uint32_t> (exidx64);
  if (4096u > 0xffffffffu - scratch_bytes
      || 4096u + scratch_bytes > 0xffffffffu - exidx_bytes - 8u)
    {
      drop_all ();
      return -3;
    }
  const uint32_t work_bytes = 4096u + scratch_bytes + exidx_bytes + 8u;
  tmp_mem work (work_bytes);
  tmp_mem set_mem (sizeof (reloc::module_set));
  if (!work.p || !set_mem.p)
    {
      drop_all ();
      return 1;
    }
  uint8_t* const sink_sector = work.p;
  uint8_t* const scratch     = work.p + 4096u;
  std::byte* const exidx_buf
      = reinterpret_cast<std::byte*> (work.p + 4096u + scratch_bytes);
  reloc::module_set& set
      = *new (set_mem.p) reloc::module_set{};
  lib_link_t link{ false, 0u, nullptr, nullptr, 0u };
  if (!flash_txn_begin ())
    {
      drop_all ();
      return 1;
    }
  flash_code_sink sink{ extent, code_off, static_cast<uint32_t> (arena_base),
                        0u,     0u,       sink_sector, false };
  reloc::stream_options opt{};
  opt.code_run = static_cast<uint32_t> (arena_base);
  opt.sink     = reloc::stream_sink{ flash_code_sink_write, &sink };
  opt.scratch  = std::span<std::byte> (reinterpret_cast<std::byte*> (scratch),
                                       scratch_bytes);
  opt.exidx    = std::span<std::byte> (exidx_buf, exidx_bytes);
  const reloc::area data_area{ std::span<std::byte> (
                                   reinterpret_cast<std::byte*> (data_blk), data_mem),
                               data_blk_addr };
  const loader::error lerr = reloc::load_split_set_stream_no_init (
      std::span<loader::byte_source* const> (srcs, 1u), opt, data_area,
      loader::symbol_source{ link_resolve, &link }, set, true);
  if (lerr != loader::error::OK)
    {
      flash_txn_end ();
      shprintf ("exec: '%s': paged link failed: %s (paged apps are single-module; .lib imports are not paged yet)\n",
                filename, scl_error_name (lerr));
      drop_all ();
      return -3;
    }
  if (!flash_code_sink_finish (&sink) || sink.flushed != sl.code_bytes)
    {
      flash_txn_end ();
      shprintf ("exec: '%s': paged code stream incomplete\n", filename);
      drop_all ();
      return -3;
    }
  reloc::module& m      = set.mods[0];
  const uint32_t entry  = reloc::sym (m, "app_entry");
  uint32_t       ib = 0u, ic = 0u, fb = 0u, fc = 0u;
  if (entry == 0u || !module_rt (m, &ib, &ic, &fb, &fc))
    {
      flash_txn_end ();
      shprintf ("exec: '%s': paged app_entry/link metadata missing\n", filename);
      drop_all ();
      return -3;
    }
  const uint32_t unix_sys = reloc::sym (m, "__unix_sys");
  pool_tmp<flash_obj_hdr> htp;
  if (htp.p == nullptr)
    {
      flash_txn_end ();
      drop_all ();
      return 1;
    }
  flash_obj_hdr& h = *htp.p;
  h                    = flash_obj_hdr{};
  h.magic              = kObjMagic;
  h.header_bytes       = sizeof (h);
  std::snprintf (h.name, sizeof h.name, "%s", filename);
  h.kind               = FK_APP;
  h.isa                = machine;
  h.file_size          = flen;
  h.file_crc           = crc;
  h.build_id           = g_build_id;
  h.code_off           = code_off;
  h.code_bytes         = m.used;
  h.data_off           = data_off;
  h.data_bytes         = data_mem;
  h.data_blk           = data_blk_addr - kAppAreaBase;
  h.data_bytes_mem     = data_mem;
  h.entry_off          = (entry & ~1u) - m.code_run;
  h.app_data_bytes     = m.data_used;
  h.app_init_off       = ic ? ib - data_blk_addr : 0u;
  h.app_init_count     = ic;
  h.app_fini_off       = fc ? fb - data_blk_addr : 0u;
  h.app_fini_count     = fc;
  h.app_exidx_off      = sl.exidx_entries ? sl.exidx_offset : 0u;
  h.app_exidx_count    = sl.exidx_entries;
  h.unix_sys_off       = unix_sys ? unix_sys - data_blk_addr : 0u;
  h.has_unix_sys       = unix_sys ? 1u : 0u;
  h.needs_stack        = nd.stack;
  h.needs_heap         = nd.heap;
  h.needs_thread_stack = nd.thread_stack;
  h.paged              = 1u;
  h.overlay            = 0u;
  h.code_base          = static_cast<uint32_t> (arena_base);
  h.rx_pages           = pl.rx_pages;
  h.span_pages         = pl.span_pages;
  h.overlay_pages      = nd.overlay_pages;
  h.page_crc_off       = page_crc_off;
  h.page_crc_count     = pl.span_pages;
  h.slot               = 0u;
  h.crc                = obj_crc (h);
  flash_write_bytes (store_rel (extent), &h, sizeof (h));
  flash_write_bytes (store_rel (extent + data_off), data_blk, data_mem);
  if (!flash_txn_end ())
    {
      drop_all ();
      return 1;
    }
  /* Build the persistent per-page CRC manifest from the just-written code
   * pages (blank padding pages included: erased flash reads 0xFF) and store
   * it in its own erased sector. Faults verify this before installing. */
  {
    if (page_crc_bytes > scratch_bytes)
      {
        drop_all ();
        return 1;
      }
    xip_cache_clean_invalidate (
        static_cast<uint32_t> (kAppStoreBase + extent + code_off), code_span);
    uint32_t* const crc_tab = reinterpret_cast<uint32_t*> (scratch);
    for (uint32_t pg = 0u; pg < pl.span_pages; ++pg)
      crc_tab[pg] = code_vmem_crc32 (
          reinterpret_cast<const void*> (
              kAppStoreBase + extent + code_off + pg * CODE_VMEM_PAGE_SIZE),
          CODE_VMEM_PAGE_SIZE);
    if (!flash_txn_begin ())
      {
        drop_all ();
        return 1;
      }
    flash_write_bytes (store_rel (extent + page_crc_off), crc_tab,
                       page_crc_bytes);
    if (!flash_txn_end ())
      {
        drop_all ();
        return 1;
      }
  }
  flash_dir_ent e{};
  e.magic        = kEntMagic;
  e.state        = 0xFFFFFFFFu;
  e.kind         = FK_APP;
  e.isa          = machine;
  e.name_hash    = nh;
  e.key_size     = flen;
  e.key_crc      = crc;
  e.key_build    = g_build_id;
  e.extent       = extent;
  e.extent_bytes = extent_bytes;
  e.data_blk     = h.data_blk;
  e.data_bytes   = data_mem;
  e.reserved[0]  = 0u;
  e.reserved[1]  = 1u; /* paged */
  while (!dir_has_free ()
         && (cache_evict_one () || libfile_evict_one () || unit_evict_one ()))
    {
    }
  unsigned      old_idx[4];
  flash_dir_ent old_ent[4];
  const unsigned nold = cache_same_name (filename, slot, e, old_idx, old_ent, 4u);
  unsigned       new_idx = 0u;
  e.generation           = s_dir_gen + 1u;
  e.crc                  = ent_crc (e);
  if (dir_add (e, old_idx, nold, &new_idx) != 0)
    {
      drop_all ();
      return 1;
    }
  for (unsigned k = 0u; k < nold; ++k)
    cache_data_block_free (old_idx[k], old_ent[k]);
  s_blk_owned[new_idx] = true;
  shprintf ("  paging %s in flash (%lu pages, %u RX, %lu overlay-window pages, "
            "%lu KB globals)\n", filename,
            static_cast<unsigned long> (pl.span_pages), static_cast<unsigned> (pl.rx_pages),
            static_cast<unsigned long> (nd.overlay_pages),
            static_cast<unsigned long> ((data_mem + 1023u) >> 10));
  return paged_finish_slot (p, slot, filename, flen, nd, arena_base, token,
                            extent, h, pl, false, guest);
}

/* Real paged native app path (MVP): kept out of line so proc_spawn's stack
 * frame stays small enough for the 8 KB RISC-V main/shell stack. Returns 0
 * and fills the slot's paged fields on success; on error the caller's fail()
 * frees the gap and SRAM after the code arena/backing are released here. */
static int __attribute__ ((noinline))
paged_load (proc_slot_t* p, unsigned slot, const char* filename, uint8_t* area,
            uint32_t file_at, uint32_t flen, const app_needs_t& nd, uint8_t* gap)
{
  auto round = [] (uint32_t v) {
    return (v + kPoolAlign - 1u) & ~(kPoolAlign - 1u);
  };
  paged_layout_t pl{};
  if (paged_elf_layout (elf_view (area + file_at, flen), &pl) != 0)
    {
      shprintf ("exec: '%s': UNIX_CODE_PAGED needs page-separated .text/.rodata "
                "and no libraries\n",
                filename);
      return -3;
    }
  if (nd.code_overlay)
    {
      shprintf ("exec: '%s': is an overlay image (load it with sys_overlay_load, "
                "not exec)\n", filename);
      return -3;
    }
  if (nd.overlay_pages > CODE_ARENA_PAGES - pl.span_pages)
    {
      shprintf ("exec: '%s': %u main pages + %lu overlay-window pages exceed "
                "the %u-page code arena\n",
                filename, static_cast<unsigned> (pl.span_pages),
                static_cast<unsigned long> (nd.overlay_pages),
                static_cast<unsigned> (CODE_ARENA_PAGES));
      return -3;
    }
  const uint32_t total_pages = pl.span_pages + nd.overlay_pages;
  const uint32_t need_bytes = pl.span_pages * CODE_VMEM_PAGE_SIZE;
  if (need_bytes == 0u || need_bytes > file_at)
    {
      shprintf ("exec: '%s': paged code needs %u bytes (%u fit below its %u-byte file)\n",
                filename, static_cast<unsigned> (need_bytes),
                static_cast<unsigned> (file_at), static_cast<unsigned> (flen));
      return -3;
    }
  const uint32_t place_sz = round (pl.data_bytes) + nd.heap;
  const uint32_t total    = place_sz + nd.stack;
  if (!proc_take_sram (p, place_sz, nd.stack))
    {
      shprintf ("exec: '%s' needs %u bytes of SRAM (globals %u, heap %u, stack %u)\n",
                filename, static_cast<unsigned> (total),
                static_cast<unsigned> (pl.data_bytes),
                static_cast<unsigned> (nd.heap),
                static_cast<unsigned> (nd.stack));
      return -3;
    }
  uint8_t* const place = p->blk;
  const uint32_t token = code_backing_add (area, total_pages, pl.span_pages);
  if (token == 0u)
    {
      shprintf ("exec: '%s': no free code-backing map entry\n", filename);
      return -2;
    }
  const uint16_t owner = static_cast<uint16_t> (slot + 1u);
  uintptr_t      arena_base = 0u;
  uint32_t       lock       = tlb_port_lock ();
  const int      arc        = code_vmem_alloc_span (&s_code_vm, owner,
                                                    total_pages, token,
                                                    &arena_base);
  tlb_port_unlock (lock);
  if (arc != CODE_VMEM_OK)
    {
      code_backing_remove (token);
      shprintf ("exec: '%s': code arena has no %u-page span (%d)\n", filename,
                static_cast<unsigned> (total_pages), arc);
      return -2;
    }
  auto drop_code = [&] () {
    lock = tlb_port_lock ();
    (void)code_vmem_free_span (&s_code_vm, owner);
    tlb_port_unlock (lock);
    code_backing_remove (token);
  };
  /* Link RX .text for the arena span, globals/data into the process block,
   * and keep the linked page images in `area` as the backing store. Zero the
   * page-image range first so alignment gaps do not retain stale app-file
   * bytes (the source file lives safely above `need_bytes`). */
  std::memset (area, 0, need_bytes);
  app_link_out_t a;
  lib_link_t     link{ false, 0u, nullptr, nullptr, 0u };
  if (app_link (filename, area + file_at, flen, nullptr, area, file_at,
                static_cast<uint32_t> (arena_base), place, place_sz, 0u, link, &a)
      != 0)
    {
      drop_code ();
      return -3;
    }
  /* Fixed code-area pages (rodata/exidx) stay resident in the arena; RX
   * pages remain the trap stubs installed by alloc_span. */
  bool fixed_ok = true;
  for (uint32_t pg = 0u; pg < pl.span_pages; ++pg)
    {
      if (!paged_map_get (pl, pg))
        continue;
      if (code_vm_install_page (nullptr,
                                arena_base + static_cast<uintptr_t> (pg) * CODE_VMEM_PAGE_SIZE,
                                area + pg * CODE_VMEM_PAGE_SIZE, CODE_VMEM_PAGE_SIZE)
              != 0
          || code_vmem_mark_resident (&s_code_vm, owner, pg) != CODE_VMEM_OK)
        {
          fixed_ok = false;
          break;
        }
    }
  if (!fixed_ok)
    {
      drop_code ();
      return -3;
    }
  /* Flush/invalidate the backing page images so a code fault on either
   * core sees the linked bytes, then keep only them (the file is dead). */
  xip_cache_clean_invalidate (static_cast<uint32_t> (reinterpret_cast<uintptr_t> (area)),
                              need_bytes);
  cpu_sync_i ();
  blk_shrink (s_area, gap, need_bytes);
  p->code_blk           = gap;
  p->code_base          = static_cast<uint32_t> (arena_base);
  p->code_paged         = true;
  p->code_owner         = owner;
  p->code_span_pages    = static_cast<uint16_t> (total_pages);
  p->code_main_pages    = static_cast<uint16_t> (pl.span_pages);
  p->code_overlay_pages = static_cast<uint16_t> (nd.overlay_pages);
  p->code_overlay_used  = 0u;
  p->code_backing_token = token;
  p->code_overlay_token = 0u;
  p->code_overlay_extent = 0u;
  p->code_rx_pages      = static_cast<uint16_t> (pl.rx_pages);
  std::memcpy (p->code_fixed_map, pl.fixed_map, sizeof p->code_fixed_map);
  for (uint32_t pg = pl.span_pages; pg < pl.span_pages + nd.overlay_pages; ++pg)
    p->code_fixed_map[pg >> 3] &= (uint8_t) ~(1u << (pg & 7u));
  p->entry_off          = a.entry_off;
  p->code_len           = flen;
  p->init_base          = a.init_base;
  p->init_count         = a.init_count;
  p->fini_base          = a.fini_base;
  p->fini_count         = a.fini_count;
  p->globals_blk        = nullptr;
  p->globals_len        = 0u;
  p->from_flash         = false;
  p->flash_extent       = 0u;
  p->lib_code_base      = 0u;
  p->lib_hdr            = nullptr;
  p->nlibs              = 0u;
  p->nux                = 0u;
  p->stack_sz           = nd.stack;
  p->stack_lo           = p->stack_blk ? p->stack_blk : p->blk + total - nd.stack;
  p->tstack_sz          = nd.thread_stack;
  p->is_elf             = true;
  uint8_t* const heap_lo = place + a.data_used;
  uint8_t* const heap_hi
      = p->stack_blk ? place + place_sz : p->blk + total - nd.stack;
#if ELF_NATIVE_RT
  app_heap_init (p, heap_lo, heap_hi);
#else
  p->heap_lo = heap_lo;
  p->heap_hi = heap_hi;
#endif
  if (a.unix_sys != 0u)
    *reinterpret_cast<const unix_api_t**> (static_cast<uintptr_t> (a.unix_sys))
        = &g_unix_api;
  if (a.exidx_count != 0u && a.exidx_base != 0u)
    dl_exidx_register (static_cast<uint32_t> (arena_base), a.code_used,
                       a.exidx_base, static_cast<int> (a.exidx_count));
  return 0;
}
/* Level-2A explicit overlay load: link (or reuse a cached) page-separated
 * UNIX_CODE_OVERLAY ELF for the parent paged app's reserved overlay window,
 * replace the window contents, and return its entry point. Logical app code
 * can therefore be larger than the arena: base code stays in its own
 * pages and only one overlay image occupies the shared window at a time.
 * The overlay is self-contained read-only code/rodata (no writable data,
 * no .lib imports, no exceptions). */
static void*
paged_overlay_load_locked (proc_slot_t* p, const char* filename)
{
  if (p == nullptr || !p->active || !p->code_paged || p->code_owner == 0u)
    {
      shprintf ("overlay: '%s': caller is not a paged app\n",
                filename ? filename : "(null)");
      return nullptr;
    }
  if (p->code_overlay_pages == 0u)
    {
      shprintf ("overlay: '%s': app has no overlay window (.overlay_pages = 0)\n",
                filename ? filename : "(null)");
      return nullptr;
    }
  if (p->worker_active)
    {
      shprintf ("overlay: '%s': cannot switch while another thread is active\n",
                filename ? filename : "(null)");
      return nullptr;
    }
  for (unsigned t = 1u; t < kMaxThreadsPerProc; ++t)
    if (p->th[t] != nullptr)
      {
        shprintf ("overlay: '%s': cannot switch while another thread is active\n",
                  filename ? filename : "(null)");
        return nullptr;
      }
  if (filename == nullptr || filename[0] == '\0')
    return nullptr;
  if (!s_flash_ready || s_dir_copy < 0 || s_cache_disabled)
    {
      shprintf ("overlay: '%s': needs the Flash app cache\n", filename);
      return nullptr;
    }

  pool_tmp<fat32_file_t> ft;
  if (ft.p == nullptr)
    return nullptr;
  s_fs_mtx.lock ();
  const int orr = fat32_file_open (&g_fs, filename, ft.p);
  s_fs_mtx.unlock ();
  if (orr != 0 || ft.p->size < 52u || ft.p->cluster_bytes == 0u
      || ft.p->size > 0xffffffffu - 1u)
    {
      shprintf ("overlay: '%s': no such overlay file\n", filename);
      return nullptr;
    }
  const uint32_t flen = ft.p->size;
  const uint32_t nclus
      = (flen + ft.p->cluster_bytes - 1u) / ft.p->cluster_bytes;
  if (nclus == 0u || nclus > 0xffffffffu / 4u)
    return nullptr;
  tmp_mem map_mem (nclus * 4u);
  if (!map_mem.p)
    return nullptr;
  uint32_t map_n = 0u;
  s_fs_mtx.lock ();
  const int cr = fat32_file_chain (ft.p,
                                   reinterpret_cast<uint32_t*> (map_mem.p),
                                   nclus, &map_n);
  s_fs_mtx.unlock ();
  if (cr != 0 || map_n != nclus)
    return nullptr;
  fat_byte_source ovl_src (ft.p, reinterpret_cast<uint32_t*> (map_mem.p), map_n);
  const elf_view  ovl (&ovl_src);
  if (ovl.rd8 (0u) != 0x7Fu || ovl.rd8 (1u) != 'E' || ovl.rd8 (2u) != 'L'
      || ovl.rd8 (3u) != 'F')
    {
      shprintf ("overlay: '%s': not an ELF overlay\n", filename);
      return nullptr;
    }
  const uint16_t machine = static_cast<uint16_t> (ovl.rd16 (18u));
  const uint16_t native_machine = ROOT_RV ? 243u : 40u;
  const uint16_t want_machine
      = p->is_guest ? (native_machine == 40u ? 243u : 40u) : native_machine;
  if (machine != want_machine)
    {
      shprintf ("overlay: '%s': ISA mismatch (overlay %u, app %u)\n", filename,
                static_cast<unsigned> (machine),
                static_cast<unsigned> (want_machine));
      return nullptr;
    }
  app_needs_t nd = elf_needs (ovl);
  if (!nd.code_overlay || nd.overlay_pages != 0u)
    {
      shprintf ("overlay: '%s': not built with UNIX_CODE_OVERLAY\n", filename);
      return nullptr;
    }
  paged_layout_t pl{};
  if (paged_elf_layout (ovl, &pl) != 0 || pl.data_bytes != 0u)
    {
      shprintf ("overlay: '%s': needs page-separated read-only code/rodata "
                "with no writable data\n", filename);
      return nullptr;
    }
  if (pl.span_pages > p->code_overlay_pages)
    {
      shprintf ("overlay: '%s': needs %u pages, app overlay window is %u pages\n",
                filename, static_cast<unsigned> (pl.span_pages),
                static_cast<unsigned> (p->code_overlay_pages));
      return nullptr;
    }
  uint32_t fcr = 0u;
  if (!crc32_view (ovl, &fcr))
    return nullptr;
  const uint32_t overlay_base
      = p->code_base
        + static_cast<uint32_t> (p->code_main_pages) * CODE_VMEM_PAGE_SIZE;
  const uint32_t nh = name_hash_ci (filename);

  uint32_t token      = 0u;
  uint32_t extent     = 0u;
  uint32_t entry_off  = 0u;
  bool     from_cache = false;
  {
    pool_tmp<flash_obj_hdr> htp;
    if (htp.p == nullptr)
      return nullptr;
    flash_obj_hdr& h = *htp.p;
    /* Loading the currently active overlay again is a no-op: return its
     * entry pointer without relinking or duplicating its directory entry. */
    if (p->code_overlay_token != 0u && p->code_overlay_extent != 0u)
      for (unsigned i = 1u; s_dir_copy >= 0 && i < kFlashDirEntries; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
          if (!ent_valid (e) || e.kind != FK_APP
              || e.extent != p->code_overlay_extent || e.isa != machine
              || e.key_size != flen || e.key_crc != fcr
              || e.key_build != g_build_id || e.name_hash != nh
              || e.reserved[1] != 2u)
            continue;
          if (!obj_read (e, &h) || h.kind != FK_APP || h.paged == 0u
              || h.overlay != 1u || h.isa != machine || h.file_size != flen
              || h.file_crc != fcr || h.build_id != g_build_id
              || h.code_base != overlay_base || h.span_pages != pl.span_pages
              || h.rx_pages != pl.rx_pages || h.overlay_pages != 0u
              || h.page_crc_count != h.span_pages
              || uint64_t (h.code_off) + uint64_t (h.span_pages) * CODE_VMEM_PAGE_SIZE
                     > e.extent_bytes
              || uint64_t (h.page_crc_off) + uint64_t (h.page_crc_count) * 4u
                     > e.extent_bytes
              || uint64_t (h.entry_off)
                     >= uint64_t (pl.span_pages) * CODE_VMEM_PAGE_SIZE
              || strcasecmp (h.name, filename) != 0)
            continue;
          uintptr_t ep = overlay_base + h.entry_off;
          if (machine == 40u)
            ep |= 1u; /* Thumb entry bit */
          return reinterpret_cast<void*> (ep);
        }
    for (unsigned i = 1u; s_dir_copy >= 0 && i < kFlashDirEntries; ++i)
      {
        flash_dir_ent e;
        std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
        if (!ent_valid (e) || e.kind != FK_APP || e.isa != machine
            || e.key_size != flen || e.key_crc != fcr || e.key_build != g_build_id
            || e.name_hash != nh || e.reserved[0] != p->slot_idx + 1u)
          continue;
        if (!obj_read (e, &h) || h.kind != FK_APP || h.paged == 0u
            || h.overlay != 1u || h.isa != machine || h.file_size != flen
            || h.file_crc != fcr || h.build_id != g_build_id
            || h.code_base != overlay_base || h.span_pages != pl.span_pages
            || h.rx_pages != pl.rx_pages || h.overlay_pages != 0u
            || h.page_crc_count != h.span_pages
            || uint64_t (h.code_off) + uint64_t (h.span_pages) * CODE_VMEM_PAGE_SIZE
                   > e.extent_bytes
            || uint64_t (h.page_crc_off) + uint64_t (h.page_crc_count) * 4u
                   > e.extent_bytes
            || uint64_t (h.entry_off)
                   >= uint64_t (pl.span_pages) * CODE_VMEM_PAGE_SIZE
            || strcasecmp (h.name, filename) != 0)
          continue;
        if (extent_running (e))
          continue;
        token = code_backing_add_flash (pl.span_pages, pl.span_pages);
        if (token == 0u)
          return nullptr;
        code_backing_set_flash (token, e.extent + h.code_off,
                                e.extent + h.page_crc_off);
        extent     = e.extent;
        entry_off  = h.entry_off;
        from_cache = true;
        break;
      }
  }

  if (!from_cache)
    {
      loader::byte_source* srcs[1] = { &ovl_src };
      reloc::stream_layout sl{};
      if (reloc::measure_split_set_no_init (
              std::span<loader::byte_source* const> (srcs, 1u), sl)
          != loader::error::OK)
        {
          shprintf ("overlay: '%s': measure failed\n", filename);
          return nullptr;
        }
      if (sl.data_bytes != 0u || sl.code_bytes > pl.span_pages * CODE_VMEM_PAGE_SIZE)
        {
          shprintf ("overlay: '%s': writable data or code does not fit its "
                    "%u-page overlay window\n",
                    filename, static_cast<unsigned> (pl.span_pages));
          return nullptr;
        }
      token = code_backing_add_flash (pl.span_pages, pl.span_pages);
      if (token == 0u)
        return nullptr;
      auto drop_token = [&] () {
        code_backing_remove (token);
        token = 0u;
      };
      const uint32_t code_off = MU_FLASH_SECTOR;
      const uint32_t code_span
          = static_cast<uint32_t> (pl.span_pages) * CODE_VMEM_PAGE_SIZE;
      const uint32_t page_crc_off = code_off + code_span;
      const uint32_t page_crc_bytes = pl.span_pages * 4u;
      const uint32_t page_crc_span
          = (page_crc_bytes + MU_FLASH_SECTOR - 1u) & ~(MU_FLASH_SECTOR - 1u);
      const uint32_t extent_bytes = page_crc_off + page_crc_span;
      if (extent_alloc (extent_bytes, &extent) != 0)
        {
          drop_token ();
          shprintf ("overlay: '%s': no free Flash extent\n", filename);
          return nullptr;
        }
      code_backing_set_flash (token, extent + code_off, extent + page_crc_off);
      const uint32_t scratch_bytes = 4096u + 8u;
      const uint64_t exidx64 = uint64_t (sl.exidx_entries) * 8u;
      if (exidx64 > 0xffffffffu || sl.exidx_entries > 0xffffffffu / 8u)
        {
          drop_token ();
          return nullptr;
        }
      const uint32_t exidx_bytes = static_cast<uint32_t> (exidx64);
      if (4096u > 0xffffffffu - scratch_bytes
          || 4096u + scratch_bytes > 0xffffffffu - exidx_bytes - 8u)
        {
          drop_token ();
          return nullptr;
        }
      const uint32_t work_bytes = 4096u + scratch_bytes + exidx_bytes + 8u;
      tmp_mem work (work_bytes);
      tmp_mem set_mem (sizeof (reloc::module_set));
      if (!work.p || !set_mem.p)
        {
          drop_token ();
          return nullptr;
        }
      uint8_t* const sink_sector = work.p;
      uint8_t* const scratch     = work.p + 4096u;
      std::byte* const exidx_buf
          = reinterpret_cast<std::byte*> (work.p + 4096u + scratch_bytes);
      reloc::module_set& set
          = *new (set_mem.p) reloc::module_set{};
      lib_link_t link{ false, 0u, nullptr, nullptr, 0u };
      if (!flash_txn_begin ())
        {
          drop_token ();
          return nullptr;
        }
      flash_code_sink sink{ extent, code_off, overlay_base, 0u, 0u,
                            sink_sector, false };
      reloc::stream_options opt{};
      opt.code_run = overlay_base;
      opt.sink     = reloc::stream_sink{ flash_code_sink_write, &sink };
      opt.scratch  = std::span<std::byte> (
          reinterpret_cast<std::byte*> (scratch), scratch_bytes);
      opt.exidx    = std::span<std::byte> (exidx_buf, exidx_bytes);
      const reloc::area data_area{};
      const loader::error lerr = reloc::load_split_set_stream_no_init (
          std::span<loader::byte_source* const> (srcs, 1u), opt, data_area,
          loader::symbol_source{ link_resolve, &link }, set, true);
      if (lerr != loader::error::OK)
        {
          flash_txn_end ();
          drop_token ();
          shprintf ("overlay: '%s': link failed: %s (overlays are read-only, "
                    "single-module code)\n", filename, scl_error_name (lerr));
          return nullptr;
        }
      if (!flash_code_sink_finish (&sink) || sink.flushed != sl.code_bytes)
        {
          flash_txn_end ();
          drop_token ();
          shprintf ("overlay: '%s': code stream incomplete\n", filename);
          return nullptr;
        }
      reloc::module& m = set.mods[0];
      uint32_t entry = reloc::sym (m, "overlay_entry");
      if (entry == 0u)
        entry = reloc::sym (m, "app_entry");
      if (entry == 0u)
        {
          flash_txn_end ();
          drop_token ();
          shprintf ("overlay: '%s': no overlay_entry/app_entry symbol\n",
                    filename);
          return nullptr;
        }
      const uint32_t entry_addr = entry & ~1u;
      if (entry_addr < overlay_base
          || entry_addr - overlay_base
                 >= pl.span_pages * CODE_VMEM_PAGE_SIZE)
        {
          flash_txn_end ();
          drop_token ();
          shprintf ("overlay: '%s': entry point outside overlay window\n",
                    filename);
          return nullptr;
        }
      entry_off = entry_addr - overlay_base;
      pool_tmp<flash_obj_hdr> htp;
      if (htp.p == nullptr)
        {
          flash_txn_end ();
          drop_token ();
          return nullptr;
        }
      flash_obj_hdr& h = *htp.p;
      h                    = flash_obj_hdr{};
      h.magic              = kObjMagic;
      h.header_bytes       = sizeof (h);
      std::snprintf (h.name, sizeof h.name, "%s", filename);
      h.kind               = FK_APP;
      h.isa                = machine;
      h.file_size          = flen;
      h.file_crc           = fcr;
      h.build_id           = g_build_id;
      h.code_off           = code_off;
      h.code_bytes         = m.used;
      h.entry_off          = entry_off;
      h.needs_stack        = nd.stack;
      h.needs_heap         = nd.heap;
      h.needs_thread_stack = nd.thread_stack;
      h.paged              = 1u;
      h.overlay            = 1u;
      h.code_base          = overlay_base;
      h.rx_pages           = pl.rx_pages;
      h.span_pages         = pl.span_pages;
      h.overlay_pages      = 0u;
      h.page_crc_off       = page_crc_off;
      h.page_crc_count     = pl.span_pages;
      h.crc                = obj_crc (h);
      flash_write_bytes (store_rel (extent), &h, sizeof (h));
      if (!flash_txn_end ())
        {
          drop_token ();
          return nullptr;
        }
      if (page_crc_bytes > scratch_bytes)
        {
          drop_token ();
          return nullptr;
        }
      xip_cache_clean_invalidate (
          static_cast<uint32_t> (kAppStoreBase + extent + code_off), code_span);
      uint32_t* const crc_tab = reinterpret_cast<uint32_t*> (scratch);
      for (uint32_t pg = 0u; pg < pl.span_pages; ++pg)
        crc_tab[pg] = code_vmem_crc32 (
            reinterpret_cast<const void*> (kAppStoreBase + extent + code_off
                                           + pg * CODE_VMEM_PAGE_SIZE),
            CODE_VMEM_PAGE_SIZE);
      if (!flash_txn_begin ())
        {
          drop_token ();
          return nullptr;
        }
      flash_write_bytes (store_rel (extent + page_crc_off), crc_tab,
                         page_crc_bytes);
      if (!flash_txn_end ())
        {
          drop_token ();
          return nullptr;
        }
      flash_dir_ent e{};
      e.magic        = kEntMagic;
      e.state        = 0xFFFFFFFFu;
      e.kind         = FK_APP;
      e.isa          = machine;
      e.name_hash    = nh;
      e.key_size     = flen;
      e.key_crc      = fcr;
      e.key_build    = g_build_id;
      e.extent       = extent;
      e.extent_bytes = extent_bytes;
      e.data_blk     = 0u;
      e.data_bytes   = 0u;
      e.reserved[0]  = static_cast<uint32_t> (p->slot_idx + 1u);
      e.reserved[1]  = 2u; /* paged overlay */
      while (!dir_has_free ()
             && (cache_evict_one () || libfile_evict_one () || unit_evict_one ()))
        {
        }
      unsigned      old_idx[4];
      flash_dir_ent old_ent[4];
      const unsigned nold
          = cache_same_name (filename, p->slot_idx, e, old_idx, old_ent, 4u);
      unsigned new_idx = 0u;
      e.generation     = s_dir_gen + 1u;
      e.crc            = ent_crc (e);
      if (dir_add (e, old_idx, nold, &new_idx) != 0)
        {
          drop_token ();
          return nullptr;
        }
      for (unsigned k = 0u; k < nold; ++k)
        cache_data_block_free (old_idx[k], old_ent[k]);
      shprintf ("  overlay %s in flash (%lu pages, %u RX)\n", filename,
                static_cast<unsigned long> (pl.span_pages),
                static_cast<unsigned> (pl.rx_pages));
    }

  /* Replace the reserved overlay window with the new image. */
  const uint8_t isa = (machine == 40u) ? CODE_VMEM_ISA_ARM
                                       : CODE_VMEM_ISA_RISCV;
  {
    const uint32_t lk = tlb_port_lock ();
    const int rr = code_vmem_remap_pages (
        &s_code_vm, p->code_owner, p->code_main_pages,
        p->code_overlay_pages, pl.span_pages, token, isa);
    tlb_port_unlock (lk);
    if (rr != CODE_VMEM_OK)
      {
        code_backing_remove (token);
        shprintf ("overlay: '%s': overlay window remap failed (%d)\n", filename,
                  rr);
        return nullptr;
      }
  }
  /* The old overlay is gone with the remap; mark the new extent active
   * before releasing the old backing so cache eviction cannot drop it while
   * its fixed pages are being installed. */
  p->code_overlay_extent = extent;
  if (p->code_overlay_token != 0u)
    {
      code_backing_remove (p->code_overlay_token);
      p->code_overlay_token = 0u;
    }
  p->code_overlay_used   = 0u;
  for (uint32_t pg = p->code_main_pages;
       pg < p->code_main_pages + p->code_overlay_pages; ++pg)
    p->code_fixed_map[pg >> 3] &= (uint8_t) ~(1u << (pg & 7u));
  for (uint32_t pg = 0u; pg < pl.span_pages; ++pg)
    {
      if (!paged_map_get (pl, pg))
        continue;
      const uint32_t lk = tlb_port_lock ();
      const bool io_ok
          = code_vm_read_page (nullptr, token + pg, s_code_stage) == 0
            && code_vm_install_page (
                   nullptr,
                   overlay_base
                       + static_cast<uintptr_t> (pg) * CODE_VMEM_PAGE_SIZE,
                   s_code_stage, CODE_VMEM_PAGE_SIZE)
                   == 0;
      const int mr = io_ok
                         ? code_vmem_mark_resident (
                               &s_code_vm, p->code_owner,
                               p->code_main_pages + pg)
                         : CODE_VMEM_E_IO;
      if (mr == CODE_VMEM_OK)
        p->code_fixed_map[(p->code_main_pages + pg) >> 3]
            |= (uint8_t) (1u << ((p->code_main_pages + pg) & 7u));
      tlb_port_unlock (lk);
      if (!io_ok || mr != CODE_VMEM_OK)
        {
          /* Leave the window stubbed (no half-loaded fixed pages). */
          const uint32_t lk2 = tlb_port_lock ();
          (void)code_vmem_remap_pages (
              &s_code_vm, p->code_owner, p->code_main_pages,
              p->code_overlay_pages, 0u, 0u, isa);
          tlb_port_unlock (lk2);
          for (uint32_t q = p->code_main_pages;
               q < p->code_main_pages + p->code_overlay_pages; ++q)
            p->code_fixed_map[q >> 3] &= (uint8_t) ~(1u << (q & 7u));
          p->code_overlay_extent = 0u;
          code_backing_remove (token);
          shprintf ("overlay: '%s': fixed-page install failed\n", filename);
          return nullptr;
        }
    }
  p->code_overlay_token  = token;
  p->code_overlay_extent = extent;
  p->code_overlay_used   = static_cast<uint16_t> (pl.span_pages);
  uintptr_t ep = overlay_base + entry_off;
  if (machine == 40u)
    ep |= 1u; /* Thumb entry bit */
  return reinterpret_cast<void*> (ep);
}

static void*
paged_overlay_load (proc_slot_t* p, const char* filename)
{
  s_code_store_mtx.lock ();
  void* const r = paged_overlay_load_locked (p, filename);
  s_code_store_mtx.unlock ();
  return r;
}

#endif /* CODE_ARENA_PAGES > 0 */

static int proc_launch (unsigned slot, const char* filename, int nargs,
                        char* const* args, bool is_guest_app, uint32_t flen);

static bool __attribute__ ((noinline))
crc32_view (const elf_view& v, uint32_t* out)
{
  uint32_t c   = 0xFFFFFFFFu;
  uint32_t off = 0u;
  uint8_t  buf[512];
  while (off < v.size ())
    {
      uint32_t n = v.size () - off;
      if (n > sizeof buf)
        n = sizeof buf;
      if (!v.read (off, buf, n))
        return false;
      c = crc32_more (c, buf, n);
      off += n;
    }
  *out = ~c;
  return true;
}

/* bench only: 0 as usual (the flash cache), 1 code in PSRAM (no cache),
 * 2 code in SRAM (as UNIX_CODE_IN_SRAM). */
static unsigned s_force_place;

static int
proc_spawn_inner (unsigned slot, const char* filename, int nargs, char* const* args)
{
  if (slot >= kMaxProcSlots || proc_at (slot)->active)
    return -1;

  proc_slot_t* p = proc_at (slot);
  share_unref_all (p);
  p->nshares = 0u;

  /* Where the file is read. With PSRAM: the largest free gap of the app
   * area, reserved while the app loads; the loader places the code from the
   * gap's start, and the gap shrinks to the code afterwards; the globals go
   * into a pool block of the exact size (globals, heap, main stack).
   * Without PSRAM: the largest free block of the SRAM pool, which becomes
   * the process's block; the loader places everything from its start, and
   * it shrinks to what was placed + heap + stack. Either way the file
   * (symbols, relocations) is moved to the end of the area and is dead once
   * loaded. fat32_read_file() stops at the buffer size, so a full buffer
   * means the file may be longer: the limit is the area - 1. */
  p->code_blk      = nullptr;
  p->code_paged    = false;
  p->code_owner    = 0u;
  p->code_evict_req = 0u;
  p->code_span_pages = 0u;
  p->code_main_pages = 0u;
  p->code_overlay_pages = 0u;
  p->code_overlay_used = 0u;
  p->code_backing_token = 0u;
  p->code_overlay_token = 0u;
  p->code_overlay_extent = 0u;
  p->code_rx_pages = 0u;
  std::memset (p->code_fixed_map, 0, sizeof p->code_fixed_map);
  p->lib_code_base = 0u;
  p->nux           = 0u;
  p->nlibs         = 0u;
  p->blk           = nullptr;
  p->stack_blk     = nullptr;
  p->blk_area      = nullptr;
  p->blk_len       = 0u;
  p->stack_lo      = nullptr;
  p->stack_sz      = 0u;
  p->tstack        = nullptr;
  p->tstack_sz     = 0u;
  p->heap_lo       = nullptr;
  p->heap_hi       = nullptr;
  p->nxheap        = 0u;
  p->globals_blk   = nullptr;
  p->globals_len   = 0u;
  p->lib_hdr       = nullptr;
  p->from_flash    = false;
  p->flash_extent  = 0u;
  p->is_elf        = false;
  p->guest_task    = 0xFFu;
  p->init_count    = 0u;
  p->fini_count    = 0u;
  p->atx           = nullptr;
  std::memset (p->eh_globals, 0, sizeof (p->eh_globals));
  for (unsigned t = 2u; t < kMaxThreadsPerProc; ++t)
    p->th[t] = nullptr;
  std::memset (p->ustack, 0, sizeof (p->ustack));
  p->useq_next = 0u;
  p->kalloc    = false;

  /* The flash code cache: open the app as a streaming FAT source and look
   * for a cache entry before allocating a RAM gap for the whole file. A hit
   * starts at once; a miss links and writes it to flash directly. This is
   * what lets an app bigger than the PSRAM app area run from XIP. */
  if (s_flash_ready && app_area_ok () && s_force_place == 0u)
    {
      pool_tmp<fat32_file_t> ft;
      if (ft.p != nullptr)
        {
          s_fs_mtx.lock ();
          const int orr = fat32_file_open (&g_fs, filename, ft.p);
          s_fs_mtx.unlock ();
          if (orr == 0 && ft.p->size >= 52u && ft.p->cluster_bytes != 0u
              && ft.p->size <= 0xffffffffu - 1u)
            {
              const uint32_t flen_f = ft.p->size;
              const uint32_t nclus
                  = (flen_f + ft.p->cluster_bytes - 1u) / ft.p->cluster_bytes;
              std::optional<tmp_mem> map_mem;
              bool                   map_ok = nclus <= 0xffffffffu / 4u;
              uint32_t               map_n  = 0u;
              if (map_ok && nclus != 0u)
                {
                  map_mem.emplace (nclus * 4u);
                  map_ok = map_mem->p != nullptr;
                }
              if (map_ok && nclus != 0u)
                {
                  s_fs_mtx.lock ();
                  const int cr = fat32_file_chain (ft.p,
                                                   reinterpret_cast<uint32_t*> (map_mem->p),
                                                   nclus, &map_n);
                  s_fs_mtx.unlock ();
                  map_ok = cr == 0 && map_n == nclus;
                }
              if (map_ok)
                {
                  fat_byte_source app_src (
                      ft.p, nclus ? reinterpret_cast<uint32_t*> (map_mem->p) : nullptr, map_n);
                  const elf_view app (&app_src);
                  const bool     magic = app.rd8 (0u) == 0x7Fu && app.rd8 (1u) == 'E'
                                         && app.rd8 (2u) == 'L' && app.rd8 (3u) == 'F';
                  const uint16_t machine = static_cast<uint16_t> (app.rd16 (18u));
                  if (!magic)
                    {
                      shprintf ("exec: '%s' is not an .ELF app (an ELF relocatable object, docs/new_app.md)\n",
                                filename);
                      return -3;
                    }
                  if (machine != 40u && machine != 243u)
                    {
                      shprintf ("exec: '%s' is an ELF file for neither ARM nor RISC-V (e_machine %u)\n",
                                filename, static_cast<unsigned> (machine));
                      return -3;
                    }
                  const bool is_guest_app = (machine == 243u) != (ROOT_RV != 0);
                  app_needs_t nd = elf_needs (app);
                  if (nd.code_overlay)
                    {
                      shprintf ("exec: '%s': is an overlay image (load it with sys_overlay_load, not exec)\n",
                                filename);
                      return -3;
                    }
                  memstat_size (filename, is_guest_app, nd);
                  bool tried_paged = false;
#if CODE_ARENA_PAGES > 0
                  if (nd.code_paged && code_arena_usable ())
                    {
                      tried_paged = true;
                      uint32_t fcr = 0u;
                      if (crc32_view (app, &fcr))
                        {
                          const int prc = paged_flash_spawn (
                              slot, filename, &app_src, flen_f, fcr, machine, nd,
                              is_guest_app);
                          if (prc == 0)
                            return proc_launch (slot, filename, nargs, args,
                                                is_guest_app, flen_f);
                          if (prc < 0)
                            return prc;
                          /* A guest has no RAM paged_load fallback: let the
                           * normal guest cache path handle it instead. */
                          if (is_guest_app)
                            tried_paged = false;
                        }
                    }
#endif
                  if (!tried_paged && !(nd.code_in_sram || s_force_place == 2u))
                    {
                      uint32_t fcr = 0u;
                      if (crc32_view (app, &fcr))
                        {
                          pool_tmp<cache_hit_t> ht;
                          const int lk = ht.p != nullptr
                                             ? cache_lookup (slot, filename, flen_f, fcr,
                                                             machine, ht.p)
                                             : -1;
                          if (lk > 0)
                            {
                              if (cache_start (slot, filename, *ht.p, nd, is_guest_app) == 0)
                                return proc_launch (slot, filename, nargs, args, is_guest_app,
                                                    flen_f);
                            }
                          else if (lk == 0
                                   && cache_build (slot, filename, app, flen_f, fcr, machine,
                                                   nd, is_guest_app)
                                          == 0)
                            return proc_launch (slot, filename, nargs, args, is_guest_app,
                                                flen_f);
                        }
                    }
                }
            }
        }
    }

  uint8_t* area    = nullptr;
  uint32_t area_sz = 0u;
  uint8_t* gap     = nullptr; /* the reserved app-area gap, while loading */
  if (app_area_ok ())
    {
      gap  = blk_take_largest (s_area, 4096u, &area_sz);
      area = gap;
    }
  if (gap == nullptr)
    {
      area   = blk_take_largest (pool (), 4096u, &area_sz);
      p->blk = area; /* shrunk once loaded */
      if (area == nullptr)
        {
          shprintf ("exec: no free SRAM in the pool (%u KB) to load '%s'\n",
                    static_cast<unsigned> (kPoolBytes >> 10), filename);
          return -2;
        }
    }
  auto fail = [&] (int rc) {
    if (p->lib_code_base != 0u)
      dl_exidx_unregister (p->lib_code_base);
    share_unref_all (p);
    p->lib_code_base = 0u;
    p->nlibs         = 0u;
    p->lib_hdr       = nullptr;
    blk_free (s_area, gap);
    blk_free (s_area, p->globals_blk);
    proc_free_sram (p);
    p->code_blk    = nullptr;
    p->globals_blk = nullptr;
    p->heap_lo     = nullptr;
    p->heap_hi     = nullptr;
    return rc;
  };
  uint32_t flen = 0u;
  s_fs_mtx.lock ();
  int fr = fat32_read_file (&g_fs, filename, area, area_sz, &flen);
  s_fs_mtx.unlock ();
  if (fr != 0 || flen < 52u /* an ELF header */)
    {
      shprintf ("exec: cannot read '%s' from FAT32\n", filename);
      return fail (-2);
    }
  if (flen >= area_sz)
    {
      shprintf ("exec: '%s' is too big (an app file is at most %u bytes now)\n", filename,
                static_cast<unsigned> (area_sz - 1u));
      return fail (-2);
    }

  const uint8_t* f      = area;
  const bool     is_elf = f[0] == 0x7Fu && f[1] == 'E' && f[2] == 'L' && f[3] == 'F';
  bool           is_guest_app = false;
  uint32_t       entry_off    = 0u;
  p->is_elf     = false;
  p->init_count = 0u;
  p->fini_count = 0u;
  p->atx        = nullptr;
  std::memset (p->eh_globals, 0, sizeof (p->eh_globals));
  for (unsigned t = 2u; t < kMaxThreadsPerProc; ++t)
    p->th[t] = nullptr;
  std::memset (p->ustack, 0, sizeof (p->ustack));
  p->useq_next  = 0u;
  p->kalloc     = false;
  if (!is_elf)
    {
      shprintf ("exec: '%s' is not an .ELF app (an ELF relocatable object, docs/new_app.md)\n",
                filename);
      return fail (-3);
    }
  /* An ARM or RISC-V .ELF: native when it is of the root's ISA, else a
   * guest on Core 1. */
  const uint16_t machine = static_cast<uint16_t> (f[18] | (f[19] << 8));
  if (machine != 40u /* EM_ARM */ && machine != 243u /* EM_RISCV */)
    {
      shprintf ("exec: '%s' is an ELF file for neither ARM nor RISC-V (e_machine %u)\n",
                filename, static_cast<unsigned> (machine));
      return fail (-3);
    }
  is_guest_app = (machine == 243u) != (ROOT_RV != 0);
  /* Move the file to the end of the area (4-byte aligned), and check
   * that what the loader places from the start stays below it. */
  uint32_t file_at = (area_sz - flen) & ~3u;
  std::memmove (area + file_at, area, flen);
  app_needs_t nd = elf_needs (elf_view (area + file_at, flen));
  if (nd.code_overlay)
    {
      shprintf ("exec: '%s': is an overlay image (load it with sys_overlay_load, not exec)\n",
                filename);
      return fail (-3);
    }
  memstat_size (filename, is_guest_app, nd); /* sizes learned from earlier runs */
  auto round = [] (uint32_t v) { return (v + kPoolAlign - 1u) & ~(kPoolAlign - 1u); };
#if CODE_ARENA_PAGES > 0
  if (gap != nullptr && nd.code_paged && !is_guest_app && code_arena_usable ())
    {
      const int prc = paged_load (p, slot, filename, area, file_at, flen, nd, gap);
      if (prc != 0)
        return fail (prc);
      return proc_launch (slot, filename, nargs, args, false, flen);
    }
#endif
  /* UNIX_CODE_IN_SRAM: the whole app in its pool block, as without PSRAM.
   * The file moves from the app-area gap into the pool's largest block,
   * and the gap is given back: no cache, no libraries. */
  if (gap != nullptr && (nd.code_in_sram || s_force_place == 2u))
    {
      uint32_t psz = 0u;
      uint8_t* pa  = blk_take_largest (pool (), 4096u, &psz);
      if (pa == nullptr || flen >= psz)
        {
          if (pa != nullptr)
            blk_free (pool (), pa);
          shprintf ("exec: '%s' asks for its code in SRAM (UNIX_CODE_IN_SRAM): "
                    "the pool's largest free block is too small for its %u-byte file\n",
                    filename, static_cast<unsigned> (flen));
          return fail (-2);
        }
      const uint32_t at = (psz - flen) & ~3u;
      std::memcpy (pa + at, area + file_at, flen);
      blk_free (s_area, gap);
      gap     = nullptr;
      area    = pa;
      area_sz = psz;
      p->blk  = pa; /* shrunk once loaded */
      file_at = at;
    }

  uint32_t code_sz  = 0u;
  uint8_t* place    = nullptr; /* where the loader places (globals, or everything) */
  uint32_t place_sz = 0u;
  uint32_t total    = 0u; /* the pool block: placed + heap + main stack */
  /* The app's libraries, of its ISA (with PSRAM): those that import from
   * the app are linked with it (its code block, its globals block); the
   * shared ones after its code, their globals in the slot's window. */
  lib_scan_t* ls = nullptr;
  struct pins_guard_t /* lib_scan's pin table is in the app area */
  {
    ~pins_guard_t () { pins_clear (); }
  } pins_guard;
  if (gap != nullptr)
    {
      if (lib_scan (filename, elf_view (area + file_at, flen), area, 0u, file_at,
                    is_guest_app, &s_scan)
          != 0)
        return fail (-3);
      ls = s_scan.n ? &s_scan : nullptr;
    }
  if (gap != nullptr)
    {
      uint32_t data = 0u;
      elf_split_bytes (elf_view (area + file_at, flen), &code_sz, &data);
      if (ls != nullptr && ls->napp != 0u)
        {
          uint32_t c = 0u, d = 0u, x = 0u;
          lib_split_bound (*ls, false, &c, &d, &x);
          code_sz += c + 64u;
          data += d + 64u;
        }
      code_sz = (code_sz + kAppAreaAlign - 1u) & ~(kAppAreaAlign - 1u);
      const uint32_t top = ls ? ls->files_lo : file_at;
      if (code_sz == 0u || code_sz > top)
        {
          shprintf ("exec: '%s' needs %u bytes of code (%u fit below its %u-byte file)\n",
                    filename, static_cast<unsigned> (code_sz), static_cast<unsigned> (top),
                    static_cast<unsigned> (flen));
          return fail (-3);
        }
      place_sz = round (data) + nd.heap;
      total    = place_sz + nd.stack;
      if (!proc_take_sram (p, place_sz, nd.stack))
        {
          uint32_t at = 0u;
          shprintf ("exec: '%s' needs %u bytes of SRAM (globals %u, heap %u, stack %u); the pool's largest free block is %u\n",
                    filename, static_cast<unsigned> (total), static_cast<unsigned> (data),
                    static_cast<unsigned> (nd.heap), static_cast<unsigned> (nd.stack),
                    static_cast<unsigned> (blk_largest (pool (), &at)));
          return fail (-3);
        }
      place = p->blk;
    }
  else
    {
      const uint32_t need = elf_placed_bytes (elf_view (area + file_at, flen));
      total               = round (need) + nd.heap + nd.stack;
      if (need > file_at || total > area_sz)
        {
          shprintf ("exec: '%s' needs %u bytes of SRAM (placed %u, heap %u, stack %u; the %u-byte file must stay above what is placed); the pool's largest free block is %u\n",
                    filename, static_cast<unsigned> (total), static_cast<unsigned> (need),
                    static_cast<unsigned> (nd.heap), static_cast<unsigned> (nd.stack),
                    static_cast<unsigned> (flen), static_cast<unsigned> (area_sz));
          return fail (-3);
        }
      place    = area;
      place_sz = file_at < round (need) + nd.heap ? file_at : round (need) + nd.heap;
    }
  uint32_t   code_end = code_sz;
  uint8_t*   libwin   = ls ? proc_lib_window_ensure (p) : nullptr;
  if (ls != nullptr && libwin == nullptr)
    {
      shprintf ("exec: '%s': no free PSRAM library window (lib_area_kb / lib_window_kb = %u)\n",
                filename, kLibWindows);
      return fail (-2);
    }
  lib_hdr_t* hdr      = ls ? reinterpret_cast<lib_hdr_t*> (libwin) : nullptr;
  lib_link_t link{ is_guest_app, 0u, nullptr, nullptr, 0u };
  if (ls != nullptr)
    {
      uint32_t used = 0u;
      if (lib_link_shared (filename, *ls, area, code_sz, hdr, libwin + kLibHdrBytes,
                           kLibWindow - kLibHdrBytes, is_guest_app, &g_unix_api, &used)
          != 0)
        return fail (-3);
      if (used != 0u)
        {
          code_end         = code_sz + used;
          p->lib_code_base = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (area + code_sz));
          link.set         = ls->set[0];
        }
      link.sys = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (&hdr->sys));
    }
  int er = elf_load (p, filename, area + file_at, flen, &entry_off,
                     is_guest_app ? nullptr : &g_unix_api, is_guest_app, gap, code_sz, link, ls,
                     hdr, place, place_sz,
                     p->stack_blk ? place + place_sz : p->blk + total - nd.stack);
  if (er == 0)
    p->entry_off = entry_off; /* not 0 when libraries come before the app */
  if (er == 0 && hdr != nullptr)
    {
      p->nlibs   = static_cast<uint8_t> (hdr->nlibs);
      p->lib_hdr = hdr->nlibs ? hdr : nullptr;
    }
  if (er != 0)
    return fail (-3);
  if (gap != nullptr)
    {
      /* The files are dead: the block keeps only the code. */
      blk_shrink (s_area, gap, (code_end + kAppAreaAlign - 1u) & ~(kAppAreaAlign - 1u));
      p->code_blk = gap;
    }
  else
    blk_shrink (pool (), p->blk, total); /* the file is dead too */
  if (p->stack_blk == nullptr)
    p->blk_len = total - nd.stack; /* the stack is blk's end */
  p->stack_sz     = nd.stack;
  p->stack_lo     = p->stack_blk ? p->stack_blk : p->blk + total - nd.stack;
  p->tstack_sz    = nd.thread_stack;
  p->is_elf       = true;
  p->from_flash   = false;
  p->flash_extent = 0u;
  p->globals_blk  = nullptr;
  p->globals_len  = 0u;

  return proc_launch (slot, filename, nargs, args, is_guest_app, flen);
}

/* Admission: allocate the descriptor from the SRAM pool, then let the
 * loader allocate what the app needs (code arena span, library window,
 * SRAM blocks, TLB space); any failure releases every partial allocation
 * here and returns a clear error. */
static int
proc_spawn (unsigned slot, const char* filename, int nargs, char* const* args)
{
  if (slot >= kMaxProcSlots || s_procs[slot] != nullptr)
    return -1;
  if (!proc_desc_acquire (slot))
    {
      shprintf ("exec: no free SRAM for a process descriptor (the pool has %lu of %lu KB)\n",
                static_cast<unsigned long> (blk_used (pool ()) >> 10),
                static_cast<unsigned long> (pool ().bytes >> 10));
      return -2;
    }
  const int rc = proc_spawn_inner (slot, filename, nargs, args);
  if (rc != 0)
    proc_desc_release (slot);
  return rc;
}

/* The slot's memory and code are ready: name it, give it its address space
 * and start it (a native thread, or a guest task on Core 1). */
static int
proc_launch (unsigned slot, const char* filename, int nargs, char* const* args,
             bool is_guest_app, uint32_t flen)
{
  proc_slot_t* p = proc_at (slot);
  std::snprintf (p->name, sizeof (p->name), "%s", filename);
  p->pid           = s_next_pid++;
  /* The command line, for main (argc, argv): the file name, then the
   * arguments, copied into the slot. */
  {
    unix_args_t* a  = &p->args;
    uint32_t     at = 0u;
    a->argc         = 0u;
    for (int i = -1; i < nargs && a->argc < UNIX_MAX_ARGS; ++i)
      {
        const char* s = (i < 0) ? filename : args[i];
        uint32_t    n = static_cast<uint32_t> (std::strlen (s)) + 1u;
        if (at + n > sizeof (a->str))
          {
            shprintf ("exec: '%s': the arguments are longer than %u bytes: the rest is left out\n",
                      filename, static_cast<unsigned> (sizeof (a->str)));
            break;
          }
        std::memcpy (a->str + at, s, n);
        a->argv[a->argc++] = a->str + at;
        at += n;
      }
    if (nargs + 1 > static_cast<int> (UNIX_MAX_ARGS))
      shprintf ("exec: '%s': at most %u arguments (with the name): the rest is left out\n",
                filename, static_cast<unsigned> (UNIX_MAX_ARGS));
    a->argv[a->argc] = nullptr;
    p->arg           = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (a));
  }
  p->slot_idx      = slot;
  p->tty_ch        = 0u; /* headless until the app actually writes to a terminal! */
  p->is_guest      = is_guest_app;
  p->code_len      = flen;
  p->th[0]         = nullptr;
  p->th[1]         = nullptr;
  p->ready         = false;
  p->done          = false;
  p->t_run0        = static_cast<uint32_t> (sysclock.now ());
  p->t_run1        = p->t_run0;
  p->stop_req      = false;
  p->exit_code     = -999;
  p->heap_used     = 0u;
  p->heap_peak     = 0u;
  p->tstack_hw     = 0u;
  p->rx_head       = 0u;
  p->rx_tail       = 0u;
  p->worker_fn     = nullptr;
  p->worker_arg    = 0u;
  p->worker_ready  = false;
  p->worker_done   = false;
  p->worker_rc     = 0;
  p->worker_active = false;
  p->seen_cpu[0]   = 0u;
  p->getcpu_n[0]   = 0u;
  p->getcpu_n[1]   = 0u;
  p->seen_cpu[1]   = is_guest_app ? 1u : 0u;
  p->active        = true;

  if (tlb_space_init (&p->space, p->name) != TLB_OK)
    {
      elf_release (p);
      p->active = false;
      return -4;
    }
  if (!share_map_process (p, is_guest_app))
    {
      tlb_space_destroy (&p->space);
      elf_release (p);
      p->active = false;
      return -4;
    }

  if (is_guest_app)
    {
      if (core1_enter_guest () != 0)
        {
          tlb_space_destroy (&p->space);
          elf_release (p);
          p->active = false;
          return -5;
        }
      uint8_t gt = 0xFFu;
      for (unsigned t = 0u; t < RV_MAX_TASKS; ++t)
        {
          bool used = false;
          for (unsigned j = 0u; j < kMaxProcSlots; ++j)
            if (proc_at (j) != p && proc_at (j)->active && proc_at (j)->is_guest
                && proc_at (j)->guest_task == t)
              {
                used = true;
                break;
              }
          if (!used)
            {
              gt = static_cast<uint8_t> (t);
              break;
            }
        }
      if (gt == 0xFFu)
        {
          shprintf ("exec: no free guest mailbox task (guest_max_tasks = %u)\n",
                    static_cast<unsigned> (GUEST_MAX_TASKS));
          tlb_space_destroy (&p->space);
          elf_release (p);
          p->active = false;
          return -6;
        }
      p->guest_task = gt;
      g_guest_active_count++;
      /* memstat: what the guest touches of its stack and heap. */
      memstat_fill (p->stack_lo, p->stack_sz);
      if (p->heap_hi > p->heap_lo)
        memstat_fill (p->heap_lo, static_cast<uint32_t> (p->heap_hi - p->heap_lo));
      rv_task_slot_t* rt = &GUEST_BRIDGE->tasks[gt];
      rt->code_addr = p->code_base;
      rt->entry_off = p->entry_off;
      rt->arg       = p->arg;
      rt->stack_top = static_cast<uint32_t> (
          reinterpret_cast<uintptr_t> (p->stack_lo + p->stack_sz));
      /* C++ .ELF guests (arm_sup): heap, constructors, destructors. */
      rt->heap_lo     = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p->heap_lo));
      rt->heap_hi     = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p->heap_hi));
      rt->init_base   = p->init_base;
      rt->init_count  = p->init_count;
      rt->fini_base   = p->fini_base;
      rt->fini_count  = p->fini_count;
      rt->exidx_base      = 0u;
      rt->exidx_count     = 0u;
      /* Its libraries: the header the supervisor reads (their __unix_sys,
       * constructors, destructors) and where their code starts. */
      rt->lib_hdr         = p->nlibs ? static_cast<uint32_t> (reinterpret_cast<uintptr_t> (p->lib_hdr)) : 0u;
      rt->lib_code        = p->lib_code_base;
      rt->lib_exidx_base  = 0u;
      rt->lib_exidx_count = 0u;
#if ROOT_RV
      {
        /* An ARM guest's sorted .ARM.exidx tables (the app's, its
         * libraries'), for arm_sup's unwinder. */
        int            n  = 0;
        const uint32_t tb = __gnu_Unwind_Find_exidx (p->code_base, &n);
        if (tb != 0u && n > 0)
          {
            rt->exidx_base  = tb;
            rt->exidx_count = static_cast<uint32_t> (n);
          }
        n                 = 0;
        const uint32_t lt = p->lib_code_base ? __gnu_Unwind_Find_exidx (p->lib_code_base, &n) : 0u;
        if (lt != 0u && n > 0 && lt != tb)
          {
            rt->lib_exidx_base  = lt;
            rt->lib_exidx_count = static_cast<uint32_t> (n);
          }
      }
#endif
      rt->stop_req  = 0u;
      rt->exit_code = 0;
      rt->state     = RV_TASK_IDLE;
      cpu_mb ();
      rt->cmd = 1u;
      return 0;
    }

  thread::attributes attr = thread::initializer;
  attr.th_stack_address    = p->stack_lo;
  attr.th_stack_size_bytes = p->stack_sz;
  {
    os_alloc_scope oas; /* exec may come from an app's thread */
    p->th[0] = new thread (p->name, proc_trampoline, p, attr);
  }
  if (p->th[0] == nullptr
      || tlb_uos_bind_thread (p->th[0], &p->space) != TLB_OK)
    {
      delete p->th[0];
      p->th[0] = nullptr;
      tlb_space_destroy (&p->space);
      elf_release (p);
      p->active = false;
      shprintf ("exec: no free TLB thread bind for the main thread\n");
      return -6;
    }
  cpu_mb ();
  p->ready = true;
  kick_other_cpu ();
  return 0;
}



/* ---- memstat: what each app really used (docs/dynamic_design.md 10.5).
 * Measured at the end of each run, kept per app name as the most over its
 * runs; `memstat` and the end of the self-test print it. Nothing changes
 * what an app is given. Stacks: µOS++ fills a thread's stack with its
 * magic word (thread::stack::initialize); a guest's stack and heap are
 * filled with the same word by Core 0 before it starts (memstat_fill).
 * The words still there at the bottom were never touched. A native heap
 * is counted exactly (app_heap_alloc); a guest's (rv_sup / arm_sup) is
 * measured as how far up it was touched. The table comes from the OS heap
 * on first use (the ARM root has no static SRAM to spare). */
constexpr uint32_t kStackMagic   = os::rtos::thread::stack::magic;
constexpr unsigned kMemstatName  = 32u;
struct memstat_t
{
  char     name[kMemstatName];
  uint16_t runs;
  bool     guest;
  bool     heap_exact; /* counted (native) or high-water (guest) */
  uint32_t stack_sz, stack_max;
  uint32_t tstack_sz, tstack_max;
  uint32_t heap_sz, heap_max; /* the first region; peak (or reach), all regions */
  /* Learned from the runs that ended by themselves (memstat_note): the most
   * they used. exec sizes the next run from them (memstat_size). */
  bool     learned;
  uint32_t learn_stack, learn_tstack, learn_heap;
};
static memstat_t* s_memstat;
static unsigned   s_nmemstat;
static unsigned   s_memstat_cap; /* grows as more distinct apps run (no fixed cap) */
static mutex      s_memstat_mtx{ "memstat" };

/* Make room for at least `need` entries; the table grows from the OS heap
 * (no fixed app count). Lock held. */
static bool
memstat_ensure_l (unsigned need)
{
  if (need <= s_memstat_cap)
    return true;
  unsigned ncap = s_memstat_cap ? s_memstat_cap : 16u;
  while (ncap < need && ncap < 4096u)
    ncap *= 2u;
  os_alloc_scope oas;
  memstat_t*     ns = new (std::nothrow) memstat_t[ncap];
  if (ns == nullptr)
    return false;
  if (s_memstat != nullptr)
    {
      std::memcpy (ns, s_memstat, s_nmemstat * sizeof (memstat_t));
      delete[] s_memstat;
    }
  s_memstat     = ns;
  s_memstat_cap = ncap;
  return true;
}

/* Every whole word of [lo, lo + len), the top one included: memstat_reach
 * scans down from it. */
static void
memstat_fill (void* lo, uint32_t len)
{
  const uintptr_t a = (reinterpret_cast<uintptr_t> (lo) + 3u) & ~uintptr_t (3u);
  const uintptr_t e = (reinterpret_cast<uintptr_t> (lo) + len) & ~uintptr_t (3u);
  for (uint32_t* w = reinterpret_cast<uint32_t*> (a); reinterpret_cast<uintptr_t> (w) < e; ++w)
    *w = kStackMagic;
}

/* Bytes of a stack [lo, lo + sz) used: its size less the magic words left
 * at its bottom. */
static uint32_t
memstat_stack_used (const uint8_t* lo, uint32_t sz)
{
  if (lo == nullptr || sz < 16u)
    return 0u;
  const uintptr_t a = (reinterpret_cast<uintptr_t> (lo) + 7u) & ~uintptr_t (7u);
  const uint32_t* w = reinterpret_cast<const uint32_t*> (a);
  const uint32_t  n = (sz - static_cast<uint32_t> (a - reinterpret_cast<uintptr_t> (lo))) / 4u;
  uint32_t        k = 0u;
  while (k < n && w[k] == kStackMagic)
    ++k;
  return sz - k * 4u;
}

/* Bytes of [lo, hi) touched from its bottom: up to the last word that is
 * not the magic word. */
static uint32_t
memstat_reach (const uint8_t* lo, const uint8_t* hi)
{
  if (lo == nullptr || hi <= lo + 8)
    return 0u;
  const uint32_t* b = reinterpret_cast<const uint32_t*> ((reinterpret_cast<uintptr_t> (lo) + 3u) & ~uintptr_t (3u));
  const uint32_t* w = reinterpret_cast<const uint32_t*> (reinterpret_cast<uintptr_t> (hi) & ~uintptr_t (3u));
  while (w > b && w[-1] == kStackMagic)
    --w;
  return static_cast<uint32_t> (reinterpret_cast<const uint8_t*> (w) - lo);
}

/* The second thread's stack, before its block is freed. */
static void
memstat_tstack (proc_slot_t* p)
{
  if (p->tstack == nullptr || p->is_guest)
    return;
  const uint32_t u = memstat_stack_used (p->tstack, p->tstack_sz);
  if (u > p->tstack_hw)
    p->tstack_hw = u;
}

/* The entry of an app (its file name, native or guest); the lock held. */
static memstat_t*
memstat_find_l (const char* name, bool guest)
{
  for (unsigned i = 0u; s_memstat && i < s_nmemstat; ++i)
    if (std::strncmp (s_memstat[i].name, name, kMemstatName - 1u) == 0
        && s_memstat[i].guest == guest)
      return &s_memstat[i];
  return nullptr;
}

/* What a learned use becomes (docs/dynamic_design.md 10.3): a stack the
 * most used + 50 %, at least + 1 KB, rounded up to 256 B; a native thread's
 * stack also above µOS++'s minimum (else µOS++ takes it from its own
 * heap). Heaps: memstat_heap_for. */
static uint32_t
memstat_round256 (uint32_t v)
{
  return (v + 255u) & ~255u;
}
static uint32_t
memstat_stack_for (uint32_t used, bool guest)
{
  uint32_t v = used + used / 2u;
  if (v < used + 1024u)
    v = used + 1024u;
  v = memstat_round256 (v);
  const uint32_t floor
      = guest ? 1024u
              : memstat_round256 (static_cast<uint32_t> (os::rtos::thread::stack::min_size ()) + 256u);
  return v < floor ? floor : (v > kStackMax ? kStackMax : v);
}

/* A native heap's first region: its peak, rounded, at most the default
 * (it grows by regions past that: no big contiguous block for it). A
 * guest's: its peak with a stack's margin (it grows too, through Core 0,
 * but each region costs a mailbox call). */
static uint32_t
memstat_heap_for (uint32_t peak, bool guest)
{
  if (guest)
    return memstat_stack_for (peak, true);
  const uint32_t v = memstat_round256 (peak);
  return v < DEFAULT_HEAP_KB * 1024u ? v : DEFAULT_HEAP_KB * 1024u;
}

/* exec: the sizes of the next run of an app from what it used before;
 * UNIX_APP_NEEDS stays a minimum. Nothing learned: nd unchanged. */
static void
memstat_size (const char* name, bool guest, app_needs_t& nd)
{
  s_memstat_mtx.lock ();
  const memstat_t* e = memstat_find_l (name, guest);
  if (e != nullptr && e->learned)
    {
      auto pick = [&] (uint32_t& field, uint32_t learnt) {
        field = (nd.declared && field > learnt) ? field : learnt;
      };
      pick (nd.stack, memstat_stack_for (e->learn_stack, guest));
      if (e->learn_tstack != 0u)
        pick (nd.thread_stack, memstat_stack_for (e->learn_tstack, guest));
      pick (nd.heap, memstat_heap_for (e->learn_heap, guest));
    }
  s_memstat_mtx.unlock ();
}

/* At the end of a run, before its blocks are freed. */
static void
memstat_note (proc_slot_t* p, bool killed)
{
  if (!p->is_elf || p->stack_lo == nullptr)
    return;
  memstat_tstack (p);
  const uint32_t stack_used = memstat_stack_used (p->stack_lo, p->stack_sz);
  const uint32_t heap_sz    = static_cast<uint32_t> (p->heap_hi - p->heap_lo);
  /* A guest: what it reached of its first region, plus the regions it
   * grew by (no count of the bytes in use: they are rv_sup's/arm_sup's). */
  uint32_t heap_max = p->is_guest ? memstat_reach (p->heap_lo, p->heap_hi) : p->heap_peak;
  if (p->is_guest)
    for (unsigned i = 0u; i < p->nxheap; ++i)
      heap_max += static_cast<uint32_t> (p->xheap[i].hi - p->xheap[i].lo);
  s_memstat_mtx.lock ();
  memstat_t* e = memstat_find_l (p->name, p->is_guest);
  if (e == nullptr && memstat_ensure_l (s_nmemstat + 1u)
      && s_nmemstat < s_memstat_cap)
    {
      e = &s_memstat[s_nmemstat++];
      std::memset (e, 0, sizeof *e);
      std::snprintf (e->name, sizeof e->name, "%.*s",
                     static_cast<int> (sizeof e->name - 1u), p->name);
      e->guest      = p->is_guest;
      e->heap_exact = !p->is_guest;
    }
  if (e != nullptr)
    {
      auto mx = [] (uint32_t& a, uint32_t b) { a = b > a ? b : a; };
      e->runs++;
      mx (e->stack_sz, p->stack_sz);
      mx (e->stack_max, stack_used);
      mx (e->tstack_sz, p->tstack_hw ? p->tstack_sz : 0u);
      mx (e->tstack_max, p->tstack_hw);
      mx (e->heap_sz, heap_sz);
      mx (e->heap_max, heap_max);
      /* No magic word left at the bottom of its stack: it may have run
       * past it (nothing traps that yet). Learn twice what it was given. */
      const bool over = stack_used + 16u >= p->stack_sz;
      if (over)
        {
          e->learned     = true;
          e->learn_stack = p->stack_sz * 2u > kStackMax ? kStackMax : p->stack_sz * 2u;
        }
      /* Every run that ended by itself: not killed, not stopped (kill,
       * Ctrl-C), not a fatal error (-1: out of memory, an uncaught
       * exception, abort, in the OS, rv_sup and arm_sup alike). */
      else if (!killed && !p->stop_req && p->exit_code != -1)
        {
          e->learned = true;
          mx (e->learn_stack, stack_used);
          mx (e->learn_tstack, p->tstack_hw);
          mx (e->learn_heap, heap_max);
        }
      /* Killed or stopped: it may not have reached its deepest path yet.
       * Learn from it too, with a bigger margin: what it used plus at
       * least 2 KB (twice what it used past 2 KB), before the usual +50%.
       * What is learned only grows: a later, deeper run raises it. */
      else if (p->exit_code != -1)
        {
          auto pad   = [] (uint32_t u) { return u + (u > 2048u ? u : 2048u); };
          e->learned = true;
          mx (e->learn_stack, pad (stack_used));
          if (p->tstack_hw != 0u)
            mx (e->learn_tstack, pad (p->tstack_hw));
          if (heap_max != 0u)
            mx (e->learn_heap, pad (heap_max));
        }
      if (over)
        shprintf ("  memstat: %s used all of its %lu-byte stack (it may have overflowed); "
                  "its next run gets %lu B\n",
                  p->name, static_cast<unsigned long> (p->stack_sz),
                  static_cast<unsigned long> (memstat_stack_for (e->learn_stack, p->is_guest)));
    }
  s_memstat_mtx.unlock ();
}

static void
memstat_print (void)
{
  s_memstat_mtx.lock ();
  shprintf ("  Memory each app used (the most over its runs; B) and what its next run gets:\n"
            "  %-30s %4s %13s %13s %15s %13s\n", "app", "runs", "stack used/of",
            "thread st.", "heap peak/first", "next st/heap");
  uint32_t given = 0u, used = 0u, next = 0u;
  for (unsigned i = 0u; s_memstat && i < s_nmemstat; ++i)
    {
      const memstat_t& e = s_memstat[i];
      char ts[16];
      if (e.tstack_sz)
        std::snprintf (ts, sizeof ts, "%lu/%lu", static_cast<unsigned long> (e.tstack_max),
                       static_cast<unsigned long> (e.tstack_sz));
      else
        std::snprintf (ts, sizeof ts, "-");
      app_needs_t nd{ DEFAULT_STACK_KB * 1024u, DEFAULT_HEAP_KB * 1024u, THREAD_STACK_KB * 1024u,
                      0u, false, false, false, false };
      if (e.learned)
        {
          nd.stack = memstat_stack_for (e.learn_stack, e.guest);
          nd.heap  = memstat_heap_for (e.learn_heap, e.guest);
        }
      char nx[24];
      std::snprintf (nx, sizeof nx, "%lu/%lu", static_cast<unsigned long> (nd.stack),
                     static_cast<unsigned long> (nd.heap));
      shprintf ("  %-30s %4u %6lu/%-6lu %13s %7lu/%-6lu %13s%s\n", e.name, e.runs,
                static_cast<unsigned long> (e.stack_max), static_cast<unsigned long> (e.stack_sz), ts,
                static_cast<unsigned long> (e.heap_max), static_cast<unsigned long> (e.heap_sz), nx,
                e.guest ? " guest" : "");
      given += e.stack_sz + e.heap_sz;
      next += nd.stack + nd.heap;
      used += e.stack_max + (e.heap_max < e.heap_sz ? e.heap_max : e.heap_sz);
    }
  shprintf ("  %u apps: stack + first heap given %lu B, used at most %lu B; their next runs: %lu B\n",
            s_nmemstat, static_cast<unsigned long> (given), static_cast<unsigned long> (used),
            static_cast<unsigned long> (next));
  s_memstat_mtx.unlock ();
}

/* Reap a single finished process slot (caller ensures p->done == true). */
static int
proc_reap_slot (unsigned slot, uint8_t* out_cpu_mask = nullptr,
                bool killed = false)
{
  proc_slot_t* p = proc_at (slot);
  memstat_note (p, killed);
  if (p->is_guest)
    {
      if (out_cpu_mask)
        *out_cpu_mask = 2u; /* Core 1 (the guest ISA) */
      int rc = p->exit_code;
      proc_release_tty (p, rc, killed);
      tlb_space_destroy (&p->space);
      elf_release (p); /* an .ELF guest: its unwind tables, if any */
      if (p->guest_task < RV_MAX_TASKS)
        {
          GUEST_BRIDGE->tasks[p->guest_task].state    = RV_TASK_IDLE;
          GUEST_BRIDGE->tasks[p->guest_task].stop_req = 0u;
        }
      p->guest_task                   = 0xFFu;
      p->active                       = false;
      p->is_guest                     = false;
      if (g_guest_active_count > 0u)
        g_guest_active_count--;
      if (g_guest_active_count == 0u)
        core1_leave_guest ();
      proc_desc_release (slot);
      return rc;
    }

  if (p->worker_active && p->th[1])
    {
      while (!p->worker_done)
        {
          tlb_uos_flush_core1_fault ();
          sysclock.sleep_for (2);
        }
      sysclock.sleep_for (4);
      tlb_uos_unbind_thread (p->th[1]);
      delete p->th[1];
      p->th[1]         = nullptr;
      p->worker_active = false;
    }
  sysclock.sleep_for (4);
  tlb_uos_flush_core1_fault ();

  if (out_cpu_mask)
    *out_cpu_mask = static_cast<uint8_t> ((p->seen_cpu[0] ? 1u : 0u)
                                          | (p->seen_cpu[1] ? 2u : 0u));

  int rc = p->exit_code;
  proc_release_tty (p, rc, killed);
  tlb_uos_unbind_thread (p->th[0]);
  tlb_space_destroy (&p->space);
  delete p->th[0];
  p->th[0]  = nullptr;
  elf_release (p);
  p->active = false;
  proc_desc_release (slot);
  return rc;
}

/* Reap any background processes that have already exited on their own. */
static void
proc_reap_finished (void)
{
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active && proc_at (i)->done)
      (void)proc_reap_slot (i);
}

static unsigned
proc_active_count (void)
{
  unsigned n = 0u;
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active)
      n++;
  return n;
}

static int
proc_find_free_slot (void)
{
  proc_reap_finished ();
  if (kProcAdmitCap != 0u && proc_active_count () >= kProcAdmitCap)
    return -1;
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (s_procs[i] == nullptr)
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
  /* Case-insensitive exact match OR match without the .ELF extension:
   * kill hello-arm stops hello-arm.elf. */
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
  if (*b == '\0' && a[0] == '.' && a[1] && a[2] && a[3] && a[4] == '\0')
    {
      char e[4] = { to_upper_ascii (a[1]), to_upper_ascii (a[2]), to_upper_ascii (a[3]), 0 };
      if (e[0] == 'E' && e[1] == 'L' && e[2] == 'F')
        return true;
    }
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

/* Non-blocking UART0 Ctrl-C check (used only by explicit `wait`). */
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

  bool target[kMaxProcSlots] = {};
  unsigned matched       = 0u;

  for (int a = 1; a < argc; ++a)
    {
      const char* arg = argv[a];
      if (std::strcmp (arg, "all") == 0 || std::strcmp (arg, "ALL") == 0
          || std::strcmp (arg, "*") == 0)
        {
          for (unsigned i = 0u; i < kMaxProcSlots; ++i)
            if (proc_at (i)->active && !target[i])
              {
                target[i] = true;
                matched++;
              }
        }
      else if (is_all_digits (arg))
        {
          uint32_t pid = static_cast<uint32_t> (std::strtoul (arg, nullptr, 10));
          for (unsigned i = 0u; i < kMaxProcSlots; ++i)
            if (proc_at (i)->active && proc_at (i)->pid == pid && !target[i])
              {
                target[i] = true;
                matched++;
              }
        }
      else
        {
          for (unsigned i = 0u; i < kMaxProcSlots; ++i)
            if (proc_at (i)->active && proc_name_matches (proc_at (i)->name, arg)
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

  /* Signal all matched processes simultaneously so they stop in parallel! */
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (target[i])
      {
        proc_at (i)->stop_req = true;
        if (proc_at (i)->is_guest && proc_at (i)->guest_task < RV_MAX_TASKS)
          GUEST_BRIDGE->tasks[proc_at (i)->guest_task].stop_req = 1u;
      }
  cpu_mb ();

  for (unsigned waited = 0u;; waited += 5u)
    {
      bool all_done = true;
      for (unsigned i = 0u; i < kMaxProcSlots; ++i)
        if (target[i] && proc_at (i)->active && !proc_at (i)->done)
          all_done = false;
      if (all_done)
        break;
      if (waited == 3000u)
        {
          for (unsigned i = 0u; i < kMaxProcSlots; ++i)
            if (target[i] && proc_at (i)->active && !proc_at (i)->done)
              shprintf ("  kill: still waiting for [pid=%lu] %s%s\n",
                        static_cast<unsigned long> (proc_at (i)->pid), proc_at (i)->name,
                        proc_at (i)->is_guest ? " (guest)" : "");
          if (g_core1_is_guest)
            guest_bridge_dump ("kill");
        }
      tlb_uos_flush_core1_fault ();
      sysclock.sleep_for (5);
    }

  bool all_ok = true;
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    {
      if (!target[i] || !proc_at (i)->active)
        continue;
      uint32_t pid  = proc_at (i)->pid;
      uint16_t asid = proc_at (i)->space.asid;
      char     nm[FAT32_NAME_MAX];
      std::snprintf (nm, sizeof (nm), "%s", proc_at (i)->name);
      uint8_t cmask = 0u;
      int     rc    = proc_reap_slot (i, &cmask, true);
      if (rc < 0)
        all_ok = false;
      shprintf ("  killed [pid=%lu cpus=%-3s asid=%u] %-14s (exit 0x%x)\n",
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
      for (unsigned i = 0u; i < kMaxProcSlots; ++i)
        {
          if (!proc_at (i)->active)
            continue;
          if (proc_at (i)->done)
            {
              uint32_t pid  = proc_at (i)->pid;
              uint16_t asid = proc_at (i)->space.asid;
              char     nm[FAT32_NAME_MAX];
              std::snprintf (nm, sizeof (nm), "%s", proc_at (i)->name);
              uint8_t cmask = 0u;
              int     rc    = proc_reap_slot (i, &cmask);
              if (rc < 0)
                all_ok = false;
              shprintf ("  done   [pid=%lu cpus=%-3s asid=%u] %-14s (exit 0x%x)\n",
                        static_cast<unsigned long> (pid), cpu_mask_str (cmask),
                        static_cast<unsigned> (asid), nm,
                        static_cast<unsigned> (rc));
            }
          else
            any_active = true;
        }
      if (!any_active)
        break;
      tlb_uos_flush_core1_fault ();
      if (uart0_poll_ctrl_c ())
        {
          shprintf ("^C (stopping waited apps...)\n");
          for (unsigned i = 0u; i < kMaxProcSlots; ++i)
            if (proc_at (i)->active)
              {
                proc_at (i)->stop_req = true;
                if (proc_at (i)->is_guest && proc_at (i)->guest_task < RV_MAX_TASKS)
                  GUEST_BRIDGE->tasks[proc_at (i)->guest_task].stop_req = 1u;
              }
          cpu_mb ();
        }
      sysclock.sleep_for (5);
    }
  return all_ok ? 0 : -1;
}

/* -------------------------------------------------------------------------
 * Shell commands
 * ------------------------------------------------------------------------- */

/* Set while a command typed at the shell runs (not the boot self-test's
 * run_shell_cmd()): only then does ls wait for a key. */
static bool s_shell_typed = false;
static char uart0_getc (void);

/* ls pauses after every kLsPage lines when typed at the shell: RETURN
 * shows the next ones. */
constexpr unsigned kLsPage = 20u;
#define LS_MORE "-- more: RETURN --"

static void
ls_cb (const fat32_dirent_info_t* e, void* ctx)
{
  unsigned& lines = *static_cast<unsigned*> (ctx);
  if (s_shell_typed && lines > 0u && lines % kLsPage == 0u)
    {
      shprintf (LS_MORE);
      for (char c = 0; c != '\r' && c != '\n';)
        c = uart0_getc ();
      shprintf ("\r%*s\r", static_cast<int> (sizeof (LS_MORE) - 1u), "");
    }
  lines++;
  shprintf ("  %-30s %8lu B  (clus %lu)\n", e->name,
            static_cast<unsigned long> (e->size),
            static_cast<unsigned long> (e->first_clus));
}

/* rm with wildcards: '*' (any run of characters) and '?' (one character),
 * case-insensitive, on the files of the root directory (long or 8.3 names). */
static bool
name_match (const char* pat, const char* name)
{
  auto up = [] (char c) { return (c >= 'a' && c <= 'z') ? char (c - 32) : c; };
  const char* star   = nullptr; /* last '*' seen, and where it resumed */
  const char* resume = nullptr;
  while (*name)
    {
      if (*pat == '*')
        {
          star   = pat++;
          resume = name;
        }
      else if (*pat == '?' || (*pat && up (*pat) == up (*name)))
        {
          pat++;
          name++;
        }
      else if (star)
        {
          pat  = star + 1;
          name = ++resume;
        }
      else
        return false;
    }
  while (*pat == '*')
    pat++;
  return *pat == '\0';
}

struct rm_match_t
{
  const char* pat;
  char        names[8][FAT32_NAME_MAX]; /* deleted after the listing, not during it */
  unsigned    n;
  bool        more;          /* more matches than names[] holds */
};

static void
rm_match_cb (const fat32_dirent_info_t* e, void* ctx)
{
  rm_match_t* m = static_cast<rm_match_t*> (ctx);
  if ((e->attr & 0x10u) || !name_match (m->pat, e->name)) /* not folders */
    return;
  if (m->n < sizeof (m->names) / sizeof (m->names[0]))
    std::strcpy (m->names[m->n++], e->name);
  else
    m->more = true;
}

/* rm NAME, or rm PATTERN with '*' / '?': 0 if at least one file went. */
static int
cmd_rm (const char* arg)
{
  if (!std::strpbrk (arg, "*?"))
    {
      int r = fat32_remove_file (&g_fs, arg);
      if (r == 0)
        shprintf ("  removed /%s\n", arg);
      else
        shprintf ("  rm: /%s not found\n", arg);
      return r;
    }
  static rm_match_t m; /* 520 B: not on the shell's stack */
  unsigned          removed = 0u, failed = 0u;
  do /* again while names[] was full */
    {
      m.pat  = arg;
      m.n    = 0u;
      m.more = false;
      if (fat32_list_root (&g_fs, rm_match_cb, &m) < 0)
        break;
      unsigned gone = 0u;
      for (unsigned i = 0u; i < m.n; ++i)
        if (fat32_remove_file (&g_fs, m.names[i]) == 0)
          {
            shprintf ("  removed /%s\n", m.names[i]);
            removed++;
            gone++;
          }
        else
          {
            shprintf ("  rm: could not remove /%s\n", m.names[i]);
            failed++;
          }
      if (gone == 0u) /* no progress: stop, do not loop */
        break;
    }
  while (m.more);
  shprintf ("  rm %s: %u removed%s\n", arg, removed,
            failed ? ", some failed" : (removed ? "" : " (no match)"));
  return removed ? 0 : -1;
}

/* The frame checks (docs/dynamic_design.md 5.1, diagnosis): frames whose
 * page does not point back, evictions refused for that, free frames found
 * written while free, and where the last such frame came from. Returns
 * true when all is clean. */
template <typename Pr>
static bool
frames_check_report (Pr pr)
{
  tlb_stats_t st;
  tlb_stats_get (&st);
  const uint32_t bad = tlb_frames_check ();
  pr ("  Frame chk  : %lu inconsistent, %lu stale evictions refused, %lu written while free\n",
      static_cast<unsigned long> (bad), static_cast<unsigned long> (st.stale_frames),
      static_cast<unsigned long> (st.poison_bad));
  if (st.poison_bad != 0u)
    {
      const unsigned long f = st.poison_frame, o = st.poison_off, t = st.poison_tag;
      if (st.poison_why == 2u)
        pr ("               last: frame %lu (+%lu), given back by the pool block at frame %lu (%lu frames) freed by pid %lu\n",
            f, o, (t >> 8) & 0xFFu, t & 0xFFu, t >> 16);
      else if (st.poison_why == 1u)
        pr ("               last: frame %lu (+%lu), freed as page asid %lu vpn 0x%lx\n",
            f, o, t >> 16, t & 0xFFFFu);
      else
        pr ("               last: frame %lu (+%lu), how it was freed unknown (why %lu)\n",
            f, o, static_cast<unsigned long> (st.poison_why));
    }
  return bad == 0u && st.stale_frames == 0u && st.poison_bad == 0u;
}

static void
cmd_free (void)
{
  proc_reap_finished ();
  tlb_stats_t    st;
  tlb_sd_stats_t sds;
  tlb_stats_get (&st);
  tlb_sd_stats_get (&sds);
  const uint32_t total_f = kArenaFrames - st.lent_frames; /* the TLB's now */
  const uint32_t used_f  = total_f - st.free_frames;

  shprintf ("  Memory       Total        Used        Free\n");
  shprintf ("  TLB Frames : %4lu KB    %4lu KB    %4lu KB  (%lu/%lu frames; the SRAM arena's %lu KB less the pool's, at least %lu KB)\n",
            static_cast<unsigned long> (total_f * 4u),
            static_cast<unsigned long> (used_f * 4u),
            static_cast<unsigned long> (st.free_frames * 4u),
            static_cast<unsigned long> (st.free_frames),
            static_cast<unsigned long> (total_f),
            static_cast<unsigned long> (kArenaBytes >> 10),
            static_cast<unsigned long> (FRAMES_MIN_KB));
  {
    /* The SRAM process pool (step 2): every process's block and second
     * thread stack. */
    uint32_t       at = 0u;
    const uint32_t u  = blk_used (pool ());
    /* The largest gap, but no more than the TLB can lend above its floor. */
    tlb_stats_t    ls;
    tlb_stats_get (&ls);
    const uint32_t room = (kArenaFrames - ls.lent_frames > kFloorFrames)
                              ? (kArenaFrames - ls.lent_frames - kFloorFrames) << 12
                              : 0u;
    uint32_t       lg   = blk_largest (pool (), &at);
    lg                  = lg < room ? lg : room;
    shprintf ("  Proc Pool  : %4lu KB    %4lu KB    %4lu KB  (SRAM arena, at most; apps' globals, heaps, stacks; largest block it can take now %lu KB)\n",
              static_cast<unsigned long> (kPoolBytes >> 10),
              static_cast<unsigned long> ((u + 1023u) >> 10),
              static_cast<unsigned long> ((kPoolBytes - u) >> 10),
              static_cast<unsigned long> (lg >> 10));
  }
  shprintf ("  VRAM Win   :  256 MB   %4lu L2     256 MB  (2-level L1->PSRAM L2)\n",
            static_cast<unsigned long> (st.l2_in_use));
  {
    /* Flash: the kernel image (OpenOCD), and the app store reserved above
     * it (docs/psram_flash_apps_design.md: the code cache and data files,
     * steps 4 and 5; nothing is written there yet). */
    extern const uint8_t __flash_image_end[];
    const uint32_t img = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (__flash_image_end))
                         - kFlashBase;
    uint32_t store_used = 0u, store_n = 0u;
    if (s_dir_copy >= 0)
      for (unsigned i = 1u; i < kFlashDirEntries; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
          if (ent_valid (e))
            {
              store_used += e.extent_bytes;
              store_n++;
            }
        }
    shprintf ("  Flash      : %5lu KB   %4lu KB   %5lu KB  (0x%08lx: kernel image to 0x%08lx; %lu KB free up to the app store)\n",
              static_cast<unsigned long> (kFlashBytes >> 10),
              static_cast<unsigned long> ((img + 1023u) >> 10),
              static_cast<unsigned long> ((kFlashBytes - img) >> 10),
              static_cast<unsigned long> (kFlashBase),
              static_cast<unsigned long> (kFlashBase + img),
              static_cast<unsigned long> ((kAppStoreBase - kFlashBase - img) >> 10));
    shprintf ("  App Store  : %5lu KB   %4lu KB   %5lu KB  (flash 0x%08lx-0x%08lx: %lu cached entr%s)\n",
              static_cast<unsigned long> (kAppStoreBytes >> 10),
              static_cast<unsigned long> ((store_used + 1023u) >> 10),
              static_cast<unsigned long> ((kAppStoreBytes - store_used) >> 10),
              static_cast<unsigned long> (kAppStoreBase),
              static_cast<unsigned long> (kAppStoreBase + kAppStoreBytes - 1u),
              static_cast<unsigned long> (store_n),
              store_n == 1u ? "y" : "ies");
  }
#if ELF_NATIVE_RT
  if (psram_heap_ok ())
    {
      uint32_t at = 0u;
      uint32_t lg = blk_largest (s_pheap, &at);
      uint32_t u  = blk_used (s_pheap);
      shprintf ("  PSRAM Heap : %4lu KB   %4lu KB    %4lu KB  (PSRAM 0x%08lx: apps' heaps when the pool is full; largest free %lu KB)\n",
                static_cast<unsigned long> (kPsramHeapBytes >> 10),
                static_cast<unsigned long> ((u + 1023u) >> 10),
                static_cast<unsigned long> ((kPsramHeapBytes - u) >> 10),
                static_cast<unsigned long> (kPsramHeapBase),
                static_cast<unsigned long> (lg >> 10));
    }
#endif
  if (app_area_ok ())
    {
      uint32_t at = 0u;
      uint32_t lg = blk_largest (s_area, &at);
      uint32_t u  = blk_used (s_area);
      shprintf ("  App Area   :  %3lu KB   %4lu KB    %4lu KB  (PSRAM 0x%08lx: app code; largest free %lu KB)\n",
                static_cast<unsigned long> (kCodeAreaBytes >> 10),
                static_cast<unsigned long> ((u + 1023u) >> 10),
                static_cast<unsigned long> ((kCodeAreaBytes - u) >> 10),
                static_cast<unsigned long> (kAppAreaBase),
                static_cast<unsigned long> (lg >> 10));
      uint32_t cu = blk_used (s_cdata);
      uint32_t cat = 0u;
      uint32_t clg = blk_largest (s_cdata, &cat);
      shprintf ("  Cache Data :  %3lu KB   %4lu KB    %4lu KB  (PSRAM 0x%08lx: cached globals; largest free %lu KB)\n",
                static_cast<unsigned long> (kCacheDataBytes >> 10),
                static_cast<unsigned long> ((cu + 1023u) >> 10),
                static_cast<unsigned long> ((kCacheDataBytes - cu) >> 10),
                static_cast<unsigned long> (kAppAreaBase + kCodeAreaBytes),
                static_cast<unsigned long> (clg >> 10));
    }
#if CODE_ARENA_PAGES > 0
  {
    code_vmem_stats_t cs;
    code_vmem_stats_get (&s_code_vm, &cs);
    const uint32_t used_kb = s_code_vm_ready ? ((cs.total_pages - cs.free_pages) * 4u) : 0u;
    const uint32_t free_kb = s_code_vm_ready ? (cs.free_pages * 4u) : CODE_ARENA_KB;
    shprintf ("  Code Arena : %4lu KB   %4lu KB    %4lu KB  (PSRAM 0x%08lx: executable pages; resident=%lu stubbed=%lu faults=%lu loads=%lu)\n",
              static_cast<unsigned long> (CODE_ARENA_KB),
              static_cast<unsigned long> (used_kb),
              static_cast<unsigned long> (free_kb),
              static_cast<unsigned long> (CODE_ARENA_BASE),
              static_cast<unsigned long> (cs.resident_pages),
              static_cast<unsigned long> (cs.stubbed_pages),
              static_cast<unsigned long> (cs.faults),
              static_cast<unsigned long> (cs.loads));
    const uint32_t avg = s_code_fault_count ? s_code_fault_us / s_code_fault_count : 0u;
    shprintf ("  Code Faults: %lu page-ins, avg %lu us, max %lu us, %lu evictions, %lu busy retries, %lu failures, limit %lu\n",
              static_cast<unsigned long> (s_code_fault_count),
              static_cast<unsigned long> (avg),
              static_cast<unsigned long> (s_code_fault_max_us),
              static_cast<unsigned long> (cs.evictions),
              static_cast<unsigned long> (s_code_busy_retries),
              static_cast<unsigned long> (s_code_fault_failures),
              static_cast<unsigned long> (s_code_vm.evict_limit));
  }
#endif
  {
    unsigned wins = 0u;
    for (unsigned i = 0u; i < kLibWindows; ++i)
      if ((s_lib_win_bits[i >> 5] & (1u << (i & 31u))) != 0u)
        wins++;
    shprintf ("  Processes  : %u active of %u slots (dynamic admission%s; descriptors in SRAM pool)\n",
              proc_active_count (), kMaxProcSlots,
              kProcAdmitCap != 0u ? ", optional cap set" : "");
    shprintf ("  Lib Windows: %u of %u used (%lu KB each, PSRAM 0x%08lx; allocated only when .libs are used)\n",
              wins, kLibWindows, static_cast<unsigned long> (LIB_WINDOW_KB),
              static_cast<unsigned long> (LIB_WINDOW_BASE));
  }
  tlb_tiered_stats_t ts;
  if (tlb_uos_tiered_stats (&ts))
    {
      shprintf ("  Tiered Swap: %4lu MiB  %4lu KB   %4lu MiB  (PSRAM " PSRAM_SWAP_MB_STR ": %lu rd/%lu wr | SD: %lu rd/%lu wr, %lu err)\n",
                static_cast<unsigned long> (st.max_swap_slots >> 8),
                static_cast<unsigned long> (st.used_swap_slots * 4u),
                static_cast<unsigned long> ((st.max_swap_slots - st.used_swap_slots) >> 8),
                static_cast<unsigned long> (ts.fast_reads),
                static_cast<unsigned long> (ts.fast_writes),
                static_cast<unsigned long> (ts.slow_reads),
                static_cast<unsigned long> (ts.slow_writes),
                static_cast<unsigned long> (sds.errors));
    }
  else
    {
      shprintf ("  SD Swap    : %4lu MiB  %4lu KB   %4lu MiB  (SD %lu rd / %lu wr, %lu err)\n",
                static_cast<unsigned long> (st.max_swap_slots >> 8),
                static_cast<unsigned long> (st.used_swap_slots * 4u),
                static_cast<unsigned long> ((st.max_swap_slots - st.used_swap_slots) >> 8),
                static_cast<unsigned long> (sds.read_pages),
                static_cast<unsigned long> (sds.write_pages),
                static_cast<unsigned long> (sds.errors));
    }
  shprintf ("  Soft-TLB   : hits=%lu misses=%lu shootdowns=%lu swaps(out=%lu in=%lu)\n",
            static_cast<unsigned long> (st.tlb_hits),
            static_cast<unsigned long> (st.tlb_misses),
            static_cast<unsigned long> (st.tlb_shootdowns),
            static_cast<unsigned long> (st.swap_outs),
            static_cast<unsigned long> (st.swap_ins));
  frames_check_report (shprintf);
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

/* A thread's real cpu_affinity() as "0", "1" or "0+1". */
static const char*
aff_str (thread* th)
{
  uint32_t m = th ? (th->cpu_affinity () & 3u) : 3u;
  return (m == 1u) ? "0" : (m == 2u) ? "1" : "0+1";
}

static void
cmd_ps (void)
{
  proc_reap_finished ();
  shprintf ("  PID  ARCH  TTY    TH  AFF  ASID  STATE   CMD\n");
  shprintf ("    0  %-4s  root    1  %-3s     0  RUN     kernel/shell\n", NATIVE_ARCH,
            aff_str (g_shell_thread));
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active)
      {
        char tty_s[8];
        if (proc_at (i)->tty_ch != 0u)
          std::snprintf (tty_s, sizeof (tty_s), "tty%u",
                         static_cast<unsigned> (proc_at (i)->tty_ch));
        else
          std::snprintf (tty_s, sizeof (tty_s), "none");
        const char* arch_s = proc_at (i)->is_guest ? GUEST_ARCH : NATIVE_ARCH;
        /* Guest-ISA apps run on Core 1 under the guest supervisor. */
        const char* aff_s
            = proc_at (i)->is_guest ? "1" : aff_str (proc_at (i)->th[0]);
        shprintf ("  %3lu  %-4s  %-5s   %u  %-3s  %4u  %-6s  %s\n",
                  static_cast<unsigned long> (proc_at (i)->pid), arch_s, tty_s,
                  proc_at (i)->worker_active ? 2u : 1u, aff_s,
                  static_cast<unsigned> (proc_at (i)->space.asid),
                  proc_at (i)->done ? "ZOMBIE" : "RUN", proc_at (i)->name);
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
  shprintf ("  Hetero Mode    : %s | " GUEST_ARCH " active=%u | hot-switches=%lu | " GUEST_ARCH " vmem traps=%lu\n",
            g_core1_is_guest ? NATIVE_ARCH " root + " GUEST_ARCH " guest (Core0=" NATIVE_CPU ", Core1=" GUEST_CPU ")"
                             : NATIVE_ARCH " root, 2x " NATIVE_CPU " SMP",
            g_guest_active_count, static_cast<unsigned long> (g_guest_switches),
            g_core1_is_guest ? static_cast<unsigned long> (GUEST_BRIDGE->fault_count)
                             : 0ul);
  shprintf ("  Scheduler      : µOS++ SMP, CPUs online %s, no thread pinned\n",
            os::rtos::scheduler::cpu_online (1u)
                ? "0+1"
                : "0 (Core 1 is the " GUEST_CPU " guest)");
}

/* -------------------------------------------------------------------------
 * UART0 raw helpers & CRC32-verified host<->RP2350 file transfer (rx / tx)
 * ------------------------------------------------------------------------- */

/* rx / tx need a buffer as big as the file. There is no static one: they
 * borrow the largest free block of the SRAM pool for the transfer (held
 * by the caller's pool_hold). Returns nullptr when the pool is full. */
static uint8_t*
xfer_area (pool_hold& h, uint32_t* size)
{
  h.blk = blk_take_largest (pool (), 1024u, size);
  return h.blk;
}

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
/* Shell-idle RX poll: sleeps 2 ms when idle so background SMP apps get ~99.9%
 * of BOTH Core 0 + Core 1, and auto-reaps finished finite apps within 2 ms! */
static char
uart0_getc_shell (void)
{
  for (;;)
    {
      int c = shell_rx_pop ();
      if (c >= 0)
        return static_cast<char> (c);
      tlb_uos_flush_core1_fault ();
      proc_reap_finished ();
      sysclock.sleep_for (2);
    }
}
#endif

/* CRC-32 (IEEE) in pieces: c = 0xFFFFFFFF, then crc32_more for each
 * piece; the CRC is ~c. */
static uint32_t
crc32_more (uint32_t c, const uint8_t* data, uint32_t len)
{
  for (uint32_t i = 0u; i < len; ++i)
    {
      c ^= data[i];
      for (int b = 0; b < 8; ++b)
        c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
    }
  return c;
}

static uint32_t
crc32_ieee (const uint8_t* data, uint32_t len)
{
  return ~crc32_more (0xFFFFFFFFu, data, len);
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
  uint32_t       xfer_sz    = 0u;
  pool_hold      hold;
  uint8_t* const xbuf = xfer_area (hold, &xfer_sz);
  if (!xbuf)
    {
      aprintf ("RX_ERR no free SRAM in the pool for the transfer\n");
      return -1;
    }
  if (expected_size == 0u || expected_size > xfer_sz)
    {
      aprintf ("RX_ERR bad size %lu (max %u)\n",
               static_cast<unsigned long> (expected_size),
               static_cast<unsigned> (xfer_sz));
      return -1;
    }
  blk_shrink (pool (), xbuf, expected_size); /* only what the file needs */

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
          *sp++         = '\0';
          uint32_t hlen = static_cast<uint32_t> (std::strlen (hex_str));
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
          std::memcpy (xbuf + got, chunk, clen);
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
          uint32_t calc = crc32_ieee (xbuf, got);
          if (calc != full_crc)
            {
              aprintf ("RX_ERR crc mismatch 0x%08lx != 0x%08lx\n",
                       static_cast<unsigned long> (calc),
                       static_cast<unsigned long> (full_crc));
              return -3;
            }
          int wr = fat32_write_file (&g_fs, fname, xbuf, got);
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
  uint32_t       flen       = 0u;
  uint32_t       xfer_sz    = 0u;
  pool_hold      hold;
  uint8_t* const xbuf = xfer_area (hold, &xfer_sz);
  if (!xbuf)
    {
      aprintf ("TX_ERR no free SRAM in the pool for the transfer\n");
      return -1;
    }
  if (fat32_read_file (&g_fs, fname, xbuf, xfer_sz, &flen)
      != 0)
    {
      aprintf ("TX_ERR cannot open '%s'\n", fname);
      return -1;
    }
  if (flen >= xfer_sz)
    {
      aprintf ("TX_ERR '%s' is bigger than the pool's largest free block (%u bytes)\n", fname,
               static_cast<unsigned> (xfer_sz));
      return -1;
    }
  blk_shrink (pool (), xbuf, flen); /* only what the file needs */
  uint32_t full_crc = crc32_ieee (xbuf, flen);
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
          uint8_t b         = xbuf[off + i];
          hbuf[2u * i]      = kHex[b >> 4];
          hbuf[2u * i + 1u] = kHex[b & 0x0Fu];
        }
      hbuf[2u * clen] = '\0';
      uint32_t ccrc   = crc32_ieee (xbuf + off, clen);
      aprintf ("D %s %08lx\n", hbuf, static_cast<unsigned long> (ccrc));
      off += clen;
    }
  aprintf ("TX_END\n");
  return 0;
}

/* -------------------------------------------------------------------------
 * The `flash` shell command and the data-file API (steps 4 and 5).
 * ------------------------------------------------------------------------- */

static bool
flash_find_entry (const char* name, flash_dir_ent* out_e, flash_obj_hdr* out_h,
                  unsigned* out_idx)
{
  if (s_dir_copy < 0)
    return false;
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e))
        continue;
      flash_obj_hdr h;
      if (!obj_read (e, &h) || strcasecmp (h.name, name) != 0)
        continue;
      if (out_e)
        *out_e = e;
      if (out_h)
        *out_h = h;
      if (out_idx)
        *out_idx = i;
      return true;
    }
  return false;
}

static bool
fat_file_size (const char* name, uint32_t* size)
{
  struct ctx_t
  {
    const char* name;
    uint32_t    size;
    bool        found;
  } ctx{ name, 0u, false };
  auto cb = [] (const fat32_dirent_info_t* e, void* p) {
    ctx_t* c = static_cast<ctx_t*> (p);
    if (strcasecmp (e->name, c->name) == 0)
      {
        c->size  = e->size;
        c->found = true;
      }
  };
  s_fs_mtx.lock ();
  (void)fat32_list_root (&g_fs, cb, &ctx);
  s_fs_mtx.unlock ();
  *size = ctx.size;
  return ctx.found;
}

static int
flash_put (const char* file, const char* name)
{
  uint32_t sz = 0u;
  if (!fat_file_size (file, &sz) || sz == 0u)
    {
      shprintf ("  flash put: '%s' not found on FAT32\n", file);
      return -1;
    }
  blk_area_t* from = &s_area;
  uint8_t*    buf  = blk_alloc (s_area, sz);
  if (buf == nullptr)
    {
      from = &pool ();
      buf  = blk_alloc (*from, sz);
    }
  if (buf == nullptr)
    {
      shprintf ("  flash put: no free SRAM/PSRAM for %lu bytes\n",
                static_cast<unsigned long> (sz));
      return -1;
    }
  auto free_buf = [&] { blk_free (*from, buf); };
  uint32_t got = 0u;
  s_fs_mtx.lock ();
  int r = fat32_read_file (&g_fs, file, buf, sz, &got);
  s_fs_mtx.unlock ();
  if (r != 0 || got != sz)
    {
      shprintf ("  flash put: cannot read '%s'\n", file);
      free_buf ();
      return -1;
    }
  const uint32_t crc = crc32_ieee (buf, sz);
  flash_dir_ent       old;
  pool_tmp<flash_obj_hdr> oldht, ht;
  if (oldht.p == nullptr || ht.p == nullptr)
    {
      shprintf ("  flash put: no pool block for the headers\n");
      free_buf ();
      return -1;
    }
  flash_obj_hdr& oldh = *oldht.p;
  unsigned            old_idx = 0u;
  if (flash_find_entry (name, &old, &oldh, &old_idx))
    {
      if (extent_running (old))
        {
          shprintf ("  flash put: '%s' is running\n", name);
          free_buf ();
          return -1;
        }
      if (dir_drop (old_idx) != 0)
        {
          free_buf ();
          return -1;
        }
      cache_data_block_free (old_idx, old);
    }
  const uint32_t data_off = MU_FLASH_SECTOR;
  const uint32_t extent_bytes
      = data_off + ((sz + MU_FLASH_SECTOR - 1u) & ~(MU_FLASH_SECTOR - 1u));
  uint32_t extent = 0u;
  if (extent_alloc (extent_bytes, &extent) != 0)
    {
      shprintf ("  flash put: the app store is full\n");
      free_buf ();
      return -1;
    }
  flash_obj_hdr& h = *ht.p;
  h.magic        = kObjMagic;
  h.header_bytes = sizeof (h);
  std::snprintf (h.name, sizeof h.name, "%s", name);
  h.kind         = FK_DATA;
  h.file_size    = sz;
  h.file_crc     = crc;
  h.build_id     = g_build_id;
  h.data_off     = data_off;
  h.data_bytes   = sz;
  h.crc          = obj_crc (h);
  if (!flash_txn_begin ())
    {
      free_buf ();
      return -1;
    }
  flash_write_bytes (store_rel (extent), &h, sizeof (h));
  flash_write_bytes (store_rel (extent + data_off), buf, sz);
  const bool wrote = flash_txn_end ();
  free_buf ();
  if (!wrote)
    return -1;

  flash_dir_ent e{};
  e.magic        = kEntMagic;
  e.state        = 0xFFFFFFFFu;
  e.kind         = FK_DATA;
  e.name_hash    = name_hash_ci (name);
  e.key_size     = sz;
  e.key_crc      = crc;
  e.key_build    = g_build_id;
  e.extent       = extent;
  e.extent_bytes = extent_bytes;
  e.data_bytes   = sz;
  e.generation   = s_dir_gen + 1u;
  e.crc          = ent_crc (e);
  while (!dir_has_free () && cache_evict_one ())
    {
    }
  if (dir_add (e) != 0)
    return -1;
  shprintf ("  flash: '%s' stored (%lu bytes at 0x%08lx)\n", name,
            static_cast<unsigned long> (sz),
            static_cast<unsigned long> (kAppStoreBase + extent + data_off));
  return 0;
}

static int run_shell_cmd (const char* line, bool echo_prompt = true);

/* Run an app to its end; its exit code (-999: it did not start). */
static int
app_run_rc (const char* app, const char* args = nullptr)
{
  char cmd[96];
  std::snprintf (cmd, sizeof cmd, "exec %s%s%s", app, args ? " " : "", args ? args : "");
  if (run_shell_cmd (cmd) != 0)
    return -999;
  proc_slot_t* lp = nullptr; /* the running one of that name */
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active && std::strcmp (proc_at (i)->name, app) == 0)
      lp = proc_at (i);
  for (unsigned t = 0u; lp && lp->active && !lp->done && t < 2000u; ++t)
    sysclock.sleep_for (5);
  const int rc = lp ? lp->exit_code : -999;
  (void)run_shell_cmd ("wait");
  return rc;
}

/* A FAT32 file into a pool block (n bytes + `extra` spare); null if
 * missing. The caller frees it. */
static uint8_t*
file_load_blk (const char* name, uint32_t extra, uint32_t* n)
{
  uint32_t sz = 0u, crc = 0u;
  if (!file_key (name, &sz, &crc))
    return nullptr;
  uint8_t* b = blk_alloc (pool (), sz + extra);
  if (b == nullptr)
    return nullptr;
  s_fs_mtx.lock ();
  const int r = fat32_read_file (&g_fs, name, b, sz, n);
  s_fs_mtx.unlock ();
  if (r != 0 || *n != sz)
    {
      blk_free (pool (), b);
      return nullptr;
    }
  return b;
}

static bool
file_store_blk (const char* name, const uint8_t* b, uint32_t n)
{
  s_fs_mtx.lock ();
  const int r = fat32_write_file (&g_fs, name, b, n);
  s_fs_mtx.unlock ();
  return r == 0;
}

/* The app entries in the directory: all (*apps) and those named EVnn
 * (*ev); the highest extent end (*top). */
static void
evtest_count (unsigned* apps, unsigned* ev, uint32_t* top)
{
  *apps = *ev = 0u;
  *top        = kFlashExtentBase;
  if (s_dir_copy < 0)
    return;
  pool_tmp<flash_obj_hdr> ht;
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e))
        continue;
      if (e.extent + e.extent_bytes > *top)
        *top = e.extent + e.extent_bytes;
      if (e.kind != FK_APP)
        continue;
      (*apps)++;
      if (ht.p != nullptr && obj_read (e, ht.p) && strncasecmp (ht.p->name, "EV", 2) == 0)
        (*ev)++;
    }
}

/* flash evtest (by hand, not in the boot self-test: about 60 directory
 * writes). Fills the cache past its limits with copies of calc-arm.elf
 * (EV00-ARM.ELF ...), then drops them; other cached apps may be evicted
 * on the way and are cached again at their next exec.
 *   1. 50 different apps: never more than 48 app entries; the oldest
 *      evicted, the newest still a hit; the cache stays on.
 *   2. The extent area limited to 4 extents of that size: 8 more apps fit
 *      only by evicting; each new extent below the limit.
 * Prints [PASS] / [FAIL] lines and a total. */
static int
flash_evtest (void)
{
  /* calc returns 0x300 + its ASID when its check passed (calc.c). */
  auto calc_ok = [] (int rc) { return rc >= 0x300; };
  constexpr unsigned kApps = 50u;
  unsigned           pass = 0u, fail = 0u;
  auto               ck   = [&] (bool ok, const char* what) {
    shprintf ("  [%s] evtest: %s\n", ok ? "PASS" : "FAIL", what);
    (ok ? pass : fail)++;
  };
  uint32_t n = 0u;
  uint8_t* b = file_load_blk ("calc-arm.elf", 4u, &n);
  if (b == nullptr)
    {
      shprintf ("  evtest: calc-arm.elf is not on the card (shell.sh --all)\n");
      return -1;
    }
  char name[16];
  /* 1. The 48-app limit. */
  unsigned       apps = 0u, ev = 0u, max_apps = 0u;
  uint32_t       top  = 0u;
  bool           runs = true, files = true;
  const uint32_t m0   = g_cache_misses;
  for (unsigned k = 0u; k < kApps; ++k)
    {
      std::snprintf (name, sizeof name, "EV%02u-ARM.ELF", k);
      std::memcpy (b + n, &k, 4u); /* a different file each time */
      files = file_store_blk (name, b, n + 4u) && files;
      runs  = calc_ok (app_run_rc (name)) && runs;
      evtest_count (&apps, &ev, &top);
      if (apps > max_apps)
        max_apps = apps;
      shprintf ("  evtest: %s cached, %u app entries\n", name, apps);
    }
  ck (files && runs, "50 copies of calc-arm.elf written and run");
  ck (g_cache_misses - m0 == kApps, "each was a miss");
  ck (max_apps <= kMaxCachedApps, "never more than 48 app entries");
  ck (!cache_current ("EV00-ARM.ELF", 40u) && !cache_current ("EV01-ARM.ELF", 40u),
      "the oldest (EV00, EV01) evicted");
  {
    const uint32_t h0 = g_cache_hits;
    ck (calc_ok (app_run_rc ("EV49-ARM.ELF")) && g_cache_hits > h0,
        "the newest (EV49) still cached: a hit");
  }
  ck (!s_cache_disabled, "the cache stays on");

  /* 2. A full extent area: room for 4 extents of this app's size. */
  evtest_count (&apps, &ev, &top);
  uint32_t ext = 0u;
  {
    pool_tmp<flash_obj_hdr> ht;
    flash_dir_ent           e;
    if (ht.p != nullptr && flash_find_entry ("EV49-ARM.ELF", &e, ht.p, nullptr))
      ext = e.extent_bytes;
  }
  s_extent_limit       = kFlashExtentBase + 4u * ext;
  const unsigned ev0   = ev;
  bool           runs2 = ext != 0u, below = ext != 0u;
  for (unsigned k = kApps; k < kApps + 8u; ++k)
    {
      std::snprintf (name, sizeof name, "EV%02u-ARM.ELF", k);
      std::memcpy (b + n, &k, 4u);
      runs2 = file_store_blk (name, b, n + 4u) && calc_ok (app_run_rc (name)) && runs2;
      pool_tmp<flash_obj_hdr> ht;
      flash_dir_ent           e;
      below = ht.p != nullptr && flash_find_entry (name, &e, ht.p, nullptr)
              && e.extent + e.extent_bytes <= s_extent_limit && below;
    }
  unsigned apps2 = 0u, ev2 = 0u;
  uint32_t top2  = 0u;
  evtest_count (&apps2, &ev2, &top2);
  shprintf ("  evtest: extent %lu B, limit 0x%08lx; EV entries %u -> %u\n",
            static_cast<unsigned long> (ext),
            static_cast<unsigned long> (kAppStoreBase + s_extent_limit), ev0, ev2);
  ck (runs2, "8 more apps run with the extent area limited to 4 extents");
  ck (below, "each new extent cached below the limit");
  ck (ev2 < ev0 + 8u, "older entries evicted to make room");
  ck (cache_current ("EV57-ARM.ELF", 40u), "the last one cached");
  s_extent_limit = kFlashExtentLimit;

  /* Clean up: drop every EVnn entry in one directory write, delete the
   * files. */
  {
    struct idx_t
    {
      unsigned v[kFlashDirEntries];
      flash_dir_ent e[kMaxCachedApps];
    };
    pool_tmp<idx_t>         it;
    pool_tmp<flash_obj_hdr> ht;
    unsigned                nd = 0u;
    if (it.p != nullptr && ht.p != nullptr && s_dir_copy >= 0)
      for (unsigned i = 1u; i < kFlashDirEntries && nd < kMaxCachedApps; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
          if (ent_valid (e) && e.kind == FK_APP && !extent_running (e)
              && obj_read (e, ht.p) && strncasecmp (ht.p->name, "EV", 2) == 0)
            {
              it.p->e[nd]   = e;
              it.p->v[nd++] = i;
            }
        }
    bool dropped = false;
    if (nd != 0u && flash_txn_begin ())
      {
        dropped = dir_commit (nullptr, 0u, it.p->v, nd) == 0;
        flash_txn_end ();
        if (dropped)
          for (unsigned k = 0u; k < nd; ++k)
            cache_data_block_free (it.p->v[k], it.p->e[k]);
      }
    for (unsigned k = 0u; k < kApps + 8u; ++k)
      {
        std::snprintf (name, sizeof name, "EV%02u-ARM.ELF", k);
        s_fs_mtx.lock ();
        (void)fat32_remove_file (&g_fs, name);
        s_fs_mtx.unlock ();
      }
    evtest_count (&apps, &ev, &top);
    ck (dropped && ev == 0u, "clean-up: the EVnn entries dropped, their files deleted");
  }
  blk_free (pool (), b);
  shprintf ("  evtest: %u passed, %u failed\n", pass, fail);
  return fail == 0u ? 0 : -1;
}

/* bench APP [runs]: the app's time with its code in flash (the cache,
 * after one run to cache it), in PSRAM (no cache) and in SRAM
 * (UNIX_CODE_IN_SRAM); the best of `runs` (default 3). "run": from its
 * launch to its end; "exec": from the exec command, loading included. */
static int
cmd_bench (const char* app, unsigned runs)
{
  static const char* const kMode[3] = { "flash", "PSRAM", "SRAM" };
  shprintf ("  bench %s, best of %u:\n", app, runs);
  for (unsigned m = 0u; m < 3u; ++m)
    {
      s_force_place = m;
      if (m == 0u)
        (void)app_run_rc (app); /* cache it */
      uint32_t best_run = 0xFFFFFFFFu, best_exec = 0xFFFFFFFFu;
      bool     ok       = true;
      for (unsigned k = 0u; k < runs && ok; ++k)
        {
          char cmd[80];
          std::snprintf (cmd, sizeof cmd, "exec %s", app);
          const uint32_t t0 = static_cast<uint32_t> (sysclock.now ());
          if (run_shell_cmd (cmd) != 0)
            {
              ok = false;
              break;
            }
          proc_slot_t* lp = nullptr;
          for (unsigned i = 0u; i < kMaxProcSlots; ++i)
            if (proc_at (i)->active && std::strcmp (proc_at (i)->name, app) == 0)
              lp = proc_at (i);
          for (unsigned t = 0u; lp && lp->active && !lp->done && t < 600000u; ++t)
            sysclock.sleep_for (1);
          if (lp == nullptr || !lp->done || lp->exit_code != 0)
            ok = false;
          else
            {
              const uint32_t run  = lp->t_run1 - lp->t_run0;
              const uint32_t exec = lp->t_run1 - t0;
              best_run  = run < best_run ? run : best_run;
              best_exec = exec < best_exec ? exec : best_exec;
            }
          (void)run_shell_cmd ("wait");
        }
      if (ok)
        shprintf ("  code in %-5s: run %lu ms, exec %lu ms\n", kMode[m],
                  static_cast<unsigned long> (best_run), static_cast<unsigned long> (best_exec));
      else
        shprintf ("  code in %-5s: n/a (did not run to a 0 exit)\n", kMode[m]);
    }
  s_force_place = 0u;
  return 0;
}

/* flash check: the store is consistent (after a power cut too): each valid
 * entry's object header reads back (its CRC), its extent is 4 KB aligned,
 * inside the extent area and overlaps no other; a data file's bytes match
 * its CRC. Prints each problem; 0: none. */
static int
flash_check (bool quiet = false)
{
  if (s_dir_copy < 0)
    {
      shprintf ("  flash check: no valid directory copy\n");
      return -1;
    }
  struct iv_t
  {
    uint32_t v[kFlashDirEntries][2];
  };
  pool_tmp<iv_t>          ivt;
  pool_tmp<flash_obj_hdr> ht;
  if (ivt.p == nullptr || ht.p == nullptr)
    return -1;
  unsigned n = 0u, bad = 0u, apps = 0u, data = 0u;
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e))
        continue;
      const bool in_area = e.extent >= kFlashExtentBase && (e.extent & (MU_FLASH_SECTOR - 1u)) == 0u
                           && e.extent_bytes != 0u && e.extent + e.extent_bytes <= kFlashExtentLimit;
      if (!in_area || !obj_read (e, ht.p)
          || (e.kind != FK_APP && e.kind != FK_DATA && e.kind != FK_LIBUNIT
              && e.kind != FK_LIBFILE && e.kind != FK_LIBSHARE))
        {
          shprintf ("  flash check: entry %u: bad extent or object header\n", i);
          bad++;
          continue;
        }
      if (e.kind == FK_DATA || e.kind == FK_LIBFILE)
        {
          data++;
          const flash_obj_hdr& h = *ht.p;
          const uint8_t* d = reinterpret_cast<const uint8_t*> (kAppStoreBase + e.extent + h.data_off);
          if (h.data_off + h.data_bytes > e.extent_bytes || crc32_ieee (d, h.data_bytes) != h.file_crc)
            {
              shprintf ("  flash check: entry %u ('%s'): its data does not match its CRC\n", i, h.name);
              bad++;
            }
        }
      else if (e.kind == FK_APP && ht.p->paged != 0u)
        {
          const flash_obj_hdr& h = *ht.p;
          const uint64_t code_end = uint64_t (h.code_off) + uint64_t (h.span_pages) * 4096u;
          const uint64_t total_pages
              = uint64_t (h.span_pages)
                + (h.overlay != 0u ? 0u : uint64_t (h.overlay_pages));
          bool paged_ok
              = h.kind == FK_APP && h.span_pages != 0u
                && h.overlay <= 1u
                && (h.overlay == 0u || h.overlay_pages == 0u)
                && h.rx_pages <= h.span_pages
                && h.code_base >= CODE_ARENA_BASE
                && h.code_base + total_pages * 4096u
                       <= uint64_t (CODE_ARENA_BASE)
                              + uint64_t (CODE_ARENA_KB) * 1024u
                && code_end <= e.extent_bytes
                && h.data_off + h.data_bytes <= e.extent_bytes
                && h.page_crc_count == h.span_pages
                && uint64_t (h.page_crc_off)
                           + uint64_t (h.page_crc_count) * 4u
                       <= e.extent_bytes;
          if (paged_ok)
            for (uint32_t pg = 0u; pg < h.span_pages; ++pg)
              {
                const uint32_t want = *reinterpret_cast<const uint32_t*> (
                    kAppStoreBase + e.extent + h.page_crc_off + pg * 4u);
                const uint32_t got = code_vmem_crc32 (
                    reinterpret_cast<const void*> (
                        kAppStoreBase + e.extent + h.code_off
                        + pg * CODE_VMEM_PAGE_SIZE),
                    CODE_VMEM_PAGE_SIZE);
                if (got != want)
                  {
                    paged_ok = false;
                    break;
                  }
              }
          if (!paged_ok)
            {
              shprintf ("  flash check: entry %u ('%s'): bad paged code layout or page CRC\n",
                        i, h.name);
              bad++;
            }
          apps++;
        }
      else if (e.kind == FK_LIBSHARE)
        {
          const flash_obj_hdr& h = *ht.p;
          if (h.kind != FK_LIBSHARE || (h.share_bytes & TLB_PAGE_MASK) != 0u
              || h.share_bytes == 0u || h.share_va < kShareVaBase
              || h.share_va + h.share_bytes > kShareVaEnd
              || h.data_off + h.share_bytes > e.extent_bytes)
            {
              shprintf ("  flash check: entry %u ('%s'): bad fixed-VA shared library layout\n",
                        i, h.name);
              bad++;
            }
          apps++;
        }
      else
        apps++;
      for (unsigned k = 0u; k < n; ++k)
        if (e.extent < ivt.p->v[k][1] && ivt.p->v[k][0] < e.extent + e.extent_bytes)
          {
            shprintf ("  flash check: entry %u overlaps another extent\n", i);
            bad++;
            break;
          }
      ivt.p->v[n][0] = e.extent;
      ivt.p->v[n][1] = e.extent + e.extent_bytes;
      n++;
    }
  if (!quiet || bad != 0u)
    shprintf ("  flash check: directory copy %d generation %lu, %u apps, %u data files: %s\n",
              s_dir_copy, static_cast<unsigned long> (s_dir_gen), apps, data,
              bad == 0u ? "OK" : "PROBLEMS");
  return bad == 0u ? 0 : -1;
}

/* The other entries of the store, as one order-independent sum (each
 * valid entry but `skip`: its extent, kind, key and name hash). */
static uint32_t
store_sum (const char* skip, unsigned* n)
{
  uint32_t sum = 0u;
  *n           = 0u;
  if (s_dir_copy < 0)
    return 0u;
  const uint32_t sh = name_hash_ci (skip);
  for (unsigned i = 1u; i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e) || e.name_hash == sh)
        continue;
      uint32_t h = fnv1a (2166136261u, &e.extent, 4u);
      h          = fnv1a (h, &e.kind, 4u);
      h          = fnv1a (h, &e.key_crc, 4u);
      h          = fnv1a (h, &e.name_hash, 4u);
      sum += h;
      (*n)++;
    }
  return sum;
}

/* The store as a power-on finds it: read the directory again and reserve
 * the cached apps' globals blocks again (no app runs during the test). */
static void
store_reboot (void)
{
  {
    blk_guard g{ s_cdata };
    s_cdata.n = 0u;
  }
  std::memset (s_blk_owned, 0, sizeof s_blk_owned);
  s_cache_disabled = false;
  flash_store_init ();
}

/* flash pctest: a power cut at every flash operation of a data file's
 * put and of its rm (each sector erase and page program, in turn): the cut
 * operation is torn (see flash_run_cut), the rest never happen; then the
 * store is read as at a power-on and must be consistent (flash check),
 * every other entry unchanged, and the file either whole (its bytes) or
 * absent. No real reboot is needed: the store's state is all in flash. */
static int
flash_pctest (void)
{
  for (unsigned i = 0u; i < kMaxProcSlots; ++i)
    if (proc_at (i)->active)
      {
        shprintf ("  pctest: end every app first (ps, kill all)\n");
        return -1;
      }
  constexpr uint32_t kSz = 6000u; /* 2 data sectors, the last one partly */
  static const char  kName[] = "PCTEST.DAT";
  uint8_t*           b       = blk_alloc (pool (), kSz);
  s_cut_old                  = blk_alloc (pool (), MU_FLASH_SECTOR);
  if (b == nullptr || s_cut_old == nullptr)
    {
      blk_free (pool (), b);
      blk_free (pool (), s_cut_old);
      s_cut_old = nullptr;
      return -1;
    }
  for (uint32_t i = 0u; i < kSz; ++i)
    b[i] = static_cast<uint8_t> (i * 31u + 7u);
  bool ok = file_store_blk (kName, b, kSz);
  /* The file's state: 1 whole, 0 absent, -1 wrong. */
  auto file_state = [&] () -> int {
    uint32_t addr = 0u, sz = 0u;
    if (!flash_data_find (kName, &addr, &sz))
      return 0;
    return (sz == kSz
            && std::memcmp (reinterpret_cast<const void*> (static_cast<uintptr_t> (addr)), b, kSz) == 0)
               ? 1
               : -1;
  };
  auto quiet_put = [&] () { return flash_put (kName, kName); };
  auto quiet_rm  = [&] () {
    pool_tmp<flash_obj_hdr> ht;
    flash_dir_ent           e;
    unsigned                idx = 0u;
    if (ht.p == nullptr || !flash_find_entry (kName, &e, ht.p, &idx))
      return 0;
    return dir_drop (idx);
  };
  unsigned points = 0u, bad = 0u, whole = 0u, absent = 0u;
  for (unsigned phase = 0u; phase < 2u && ok; ++phase)
    {
      /* phase 0: put (the file absent before); phase 1: rm (present). */
      for (uint32_t k = 1u;; ++k)
        {
          (void)quiet_rm ();
          if (phase == 1u && quiet_put () != 0)
            {
              ok = false;
              break;
            }
          unsigned       n0 = 0u;
          const uint32_t s0 = store_sum (kName, &n0);
          s_cut_count = 0u;
          s_cut_done  = false;
          s_cut_tear  = 1u + (k * 97u) % 255u;
          s_cut_at    = k;
          (void)(phase == 0u ? quiet_put () : quiet_rm ());
          const bool cut = s_cut_done;
          s_cut_at       = 0u;
          if (!cut)
            break; /* k is past the last operation: every point done */
          store_reboot ();
          points++;
          unsigned       n1 = 0u;
          const uint32_t s1 = store_sum (kName, &n1);
          const int      fs = file_state ();
          const bool     good = s_dir_copy >= 0 && flash_check (true) == 0 && s1 == s0
                            && n1 == n0 && fs >= 0;
          if (fs == 1)
            whole++;
          else if (fs == 0)
            absent++;
          if (!good)
            {
              bad++;
              shprintf ("  pctest: %s, cut at operation %lu: FAIL (dir copy %d, others %s, file %s)\n",
                        phase == 0u ? "put" : "rm", static_cast<unsigned long> (k), s_dir_copy,
                        s1 == s0 && n1 == n0 ? "kept" : "CHANGED",
                        fs == 1 ? "whole" : fs == 0 ? "absent" : "WRONG");
            }
        }
      shprintf ("  pctest: %s: every flash operation cut in turn\n", phase == 0u ? "put" : "rm");
    }
  (void)quiet_rm ();
  s_fs_mtx.lock ();
  (void)fat32_remove_file (&g_fs, kName);
  s_fs_mtx.unlock ();
  store_reboot ();
  blk_free (pool (), s_cut_old);
  s_cut_old = nullptr;
  blk_free (pool (), b);
  const bool pass = ok && bad == 0u && flash_check () == 0;
  shprintf ("  pctest: %u cut points (file whole after %u, absent after %u), %u bad: %s\n",
            points, whole, absent, bad, pass ? "PASS" : "FAIL");
  return pass ? 0 : -1;
}

static int
cmd_flash (int argc, char* argv[])
{
  if (argc >= 2 && std::strcmp (argv[1], "check") == 0)
    return flash_check ();
  if (argc >= 2 && std::strcmp (argv[1], "pctest") == 0)
    return flash_pctest ();
  if (argc >= 2 && std::strcmp (argv[1], "evtest") == 0)
    return flash_evtest ();
  if (argc >= 2 && std::strcmp (argv[1], "test") == 0)
    return flash_selftest ();
  if (argc >= 2 && std::strcmp (argv[1], "stress") == 0)
    {
      for (unsigned i = 0u; i < 50u; ++i)
        {
          shprintf ("stress %u\n", i);
          if (flash_selftest () != 0)
            return -1;
        }
      return 0;
    }
  if (argc >= 2 && std::strcmp (argv[1], "put") == 0 && argc >= 3)
    return flash_put (argv[2], argc >= 4 ? argv[3] : argv[2]);
  if (argc >= 2 && std::strcmp (argv[1], "rm") == 0 && argc >= 3)
    {
      int r = -1;
      for (int a = 2; a < argc; ++a)
        {
          flash_dir_ent           e;
          pool_tmp<flash_obj_hdr> ht;
          unsigned                idx = 0u;
          if (ht.p == nullptr || !flash_find_entry (argv[a], &e, ht.p, &idx))
            {
              shprintf ("  flash rm: '%s' not found\n", argv[a]);
              continue;
            }
          if (extent_running (e))
            {
              shprintf ("  flash rm: '%s' is running\n", argv[a]);
              continue;
            }
          if (dir_drop (idx) == 0)
            {
              cache_data_block_free (idx, e);
              s_cache_disabled = false;
              shprintf ("  flash: '%s' dropped\n", argv[a]);
              r = 0;
            }
        }
      return r;
    }
  if (argc >= 2 && std::strcmp (argv[1], "clear") == 0)
    {
      struct idx_t
      {
        unsigned v[kFlashDirEntries];
      };
      pool_tmp<idx_t> it;
      if (it.p == nullptr)
        return -1;
      unsigned* const idx = it.p->v;
      unsigned        n   = 0u;
      if (s_dir_copy >= 0)
        for (unsigned i = 1u; i < kFlashDirEntries; ++i)
          {
            flash_dir_ent e;
            std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
            if (ent_valid (e) && !extent_running (e))
              idx[n++] = i;
          }
      unsigned gone = 0u;
      for (unsigned k = 0u; k < n; ++k)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy, idx[k]), sizeof (e));
          if (ent_valid (e) && dir_drop (idx[k]) == 0)
            {
              cache_data_block_free (idx[k], e);
              gone++;
            }
        }
      s_cache_disabled = false;
      shprintf ("  flash: %u entr%s dropped\n", gone,
                gone == 1u ? "y" : "ies");
      return 0;
    }

  /* list */
  shprintf ("  Flash app store: %lu KB at 0x%08lx, directory copy %d generation %lu\n",
            static_cast<unsigned long> (kAppStoreBytes >> 10),
            static_cast<unsigned long> (kAppStoreBase),
            s_dir_copy, static_cast<unsigned long> (s_dir_gen));
  unsigned n = 0u;
  if (s_dir_copy >= 0)
    for (unsigned i = 1u; i < kFlashDirEntries; ++i)
      {
        flash_dir_ent e;
        std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
        if (!ent_valid (e))
          continue;
        pool_tmp<flash_obj_hdr> ht;
        if (ht.p == nullptr)
          break;
        flash_obj_hdr& h = *ht.p;
        if (!obj_read (e, &h))
          continue;
        if (e.kind == FK_APP)
          shprintf ("  %-4s %-28s %8lu B  extent 0x%08lx (%lu KB)  globals %lu B%s\n",
                    "app", h.name, static_cast<unsigned long> (h.file_size),
                    static_cast<unsigned long> (kAppStoreBase + e.extent),
                    static_cast<unsigned long> ((e.extent_bytes + 1023u) >> 10),
                    static_cast<unsigned long> (h.data_bytes_mem),
                    h.slot ? "  (slot-bound)" : "");
        else if (e.kind == FK_LIBUNIT)
          shprintf ("  %-4s %-28s %8lu B  extent 0x%08lx (%lu KB)  window +%lu, %lu B\n",
                    "lib", h.name, static_cast<unsigned long> (h.file_size),
                    static_cast<unsigned long> (kAppStoreBase + e.extent),
                    static_cast<unsigned long> ((e.extent_bytes + 1023u) >> 10),
                    static_cast<unsigned long> (h.win_off),
                    static_cast<unsigned long> (h.win_bytes));
        else if (e.kind == FK_LIBSHARE)
          shprintf ("  %-4s %-28s %8lu B  extent 0x%08lx (%lu KB)  VA 0x%08lx, %lu B\n",
                    "shar", h.name, static_cast<unsigned long> (h.file_size),
                    static_cast<unsigned long> (kAppStoreBase + e.extent),
                    static_cast<unsigned long> ((e.extent_bytes + 1023u) >> 10),
                    static_cast<unsigned long> (h.share_va),
                    static_cast<unsigned long> (h.share_bytes));
        else
          shprintf ("  %-4s %-28s %8lu B  extent 0x%08lx (%lu KB)\n",
                    e.kind == FK_LIBFILE ? "file" : "data", h.name, static_cast<unsigned long> (h.file_size),
                    static_cast<unsigned long> (kAppStoreBase + e.extent),
                    static_cast<unsigned long> ((e.extent_bytes + 1023u) >> 10));
        n++;
      }
  shprintf ("  %u entr%s, cache hits %lu / misses %lu\n", n,
            n == 1u ? "y" : "ies", static_cast<unsigned long> (g_cache_hits),
            static_cast<unsigned long> (g_cache_misses));
  shprintf ("  freeze: longest XIP-off call %lu us; Core 1 parked: last %lu us, longest %lu us\n",
            static_cast<unsigned long> (g_xipoff_max_us),
            static_cast<unsigned long> (g_freeze_last_us),
            static_cast<unsigned long> (g_freeze_max_us));
  return 0;
}

/* The store entries that hold the library file `lib`: apps linked with it
 * (per app) and the shared copies (units) of it, not in use unless
 * `running`: their indices in idx[] (at most max). */
static unsigned
lib_users (const char* lib, unsigned* idx, unsigned max, bool running = false)
{
  unsigned n = 0u;
  if (s_dir_copy < 0)
    return 0u;
  pool_tmp<flash_obj_hdr> ht;
  if (ht.p == nullptr)
    return 0u;
  flash_obj_hdr& h = *ht.p;
  for (unsigned i = 1u; i < kFlashDirEntries && n < max; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e)
          || (e.kind != FK_APP && e.kind != FK_LIBUNIT && e.kind != FK_LIBSHARE)
          || !obj_read (e, &h))
        continue;
      if (!running
          && (extent_running (e)
              || (e.kind == FK_LIBUNIT && slot_busy (e))
              || (e.kind == FK_LIBSHARE && share_busy (e.extent))))
        continue;
      for (unsigned k = 0u; k < h.nlibfiles && k < kMaxLibs; ++k)
        if (strcasecmp (h.libfiles[k].name, lib) == 0)
          {
            idx[n++] = i;
            break;
          }
    }
  return n;
}

static bool
ends_with_lib (const char* name)
{
  const size_t n = std::strlen (name);
  return n > 4u && strcasecmp (name + n - 4u, ".lib") == 0;
}

static void
lib_ls_cb (const fat32_dirent_info_t* e, void* ctx)
{
  if (!ends_with_lib (e->name))
    return;
  ++*static_cast<unsigned*> (ctx);
  unsigned       idx[64];
  const unsigned users = lib_users (e->name, idx, 64u, true);
  shprintf ("  %-28s %8lu B  in %u store entr%s\n", e->name,
            static_cast<unsigned long> (e->size), users, users == 1u ? "y" : "ies");
}

/* lib ls: the library files on the card; the shared copies (one per slot:
 * code in flash, globals in the slot's window); the cached apps with the
 * libraries linked with them. lib rm NAME...: drop every store entry that
 * holds NAME, with what is linked against it (the file on the card stays:
 * `rm` deletes it); the next exec links it again. */
static int
cmd_lib (int argc, char* argv[])
{
  if (argc >= 3 && std::strcmp (argv[1], "rm") == 0)
    {
      int r = 0;
      for (int a = 2; a < argc; ++a)
        {
          struct idx_t
          {
            unsigned v[kFlashDirEntries];
          };
          pool_tmp<idx_t> it;
          if (it.p == nullptr)
            return -1;
          unsigned* const idx  = it.p->v;
          const unsigned  n    = lib_users (argv[a], idx, kFlashDirEntries);
          unsigned        busy = 0u;
          {
            unsigned all[64];
            const unsigned na = lib_users (argv[a], all, 64u, true);
            busy              = na > n ? na - n : 0u;
          }
          unsigned gone = 0u, failed = 0u;
          for (unsigned k = 0u; k < n; ++k)
            {
              flash_dir_ent e;
              std::memcpy (&e, dir_ent_at (s_dir_copy, idx[k]), sizeof (e));
              if (!ent_valid (e))
                continue; /* gone with a shared copy */
              bool ok = false;
              if (e.kind == FK_LIBUNIT || e.kind == FK_LIBSHARE)
                ok = store_drop_cascade (idx[k]);
              else if (dir_drop (idx[k]) == 0)
                {
                  cache_data_block_free (idx[k], e);
                  ok = true;
                }
              gone += ok ? 1u : 0u;
              failed += ok ? 0u : 1u;
            }
          /* The file's copy in the store: linked from at the next exec,
           * copied again. */
          {
            flash_dir_ent           fe;
            pool_tmp<flash_obj_hdr> fh;
            unsigned                fi = 0u;
            if (fh.p != nullptr && flash_find_entry (argv[a], &fe, fh.p, &fi)
                && fe.kind == FK_LIBFILE && dir_drop (fi) == 0)
              gone++;
          }
          if (gone != 0u)
            s_cache_disabled = false;
          shprintf ("  lib: '%s': %u store entr%s dropped (with what was linked against them)%s\n",
                    argv[a], gone, gone == 1u ? "y" : "ies",
                    busy ? " (some in use: kept)" : "");
          if (failed != 0u)
            r = -1;
        }
      return r;
    }
  if (argc >= 2 && std::strcmp (argv[1], "ls") != 0)
    {
      shprintf ("  usage: lib [ls] | lib rm <name.lib> [...]\n");
      return -1;
    }
  shprintf ("  Library files on the card:\n");
  unsigned nf = 0u;
  s_fs_mtx.lock ();
  const int fr = fat32_list_root (&g_fs, lib_ls_cb, &nf);
  s_fs_mtx.unlock ();
  if (nf == 0u)
    shprintf ("  (none)\n");
  pool_tmp<flash_obj_hdr> ht;
  if (ht.p == nullptr)
    return -1;
  flash_obj_hdr& h = *ht.p;
  shprintf ("  Shared libraries in flash (per slot and fixed-VA global):\n");
  unsigned nu = 0u;
  for (unsigned i = 1u; s_dir_copy >= 0 && i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e) || (e.kind != FK_LIBUNIT && e.kind != FK_LIBSHARE)
          || !obj_read (e, &h))
        continue;
      if (e.kind == FK_LIBSHARE)
        shprintf ("  global VA 0x%08lx (%lu B): %lu KB code, %lu exports:",
                  static_cast<unsigned long> (h.share_va),
                  static_cast<unsigned long> (h.share_bytes),
                  static_cast<unsigned long> ((h.code_bytes + 1023u) >> 10),
                  static_cast<unsigned long> (h.nexports));
      else
        shprintf ("  slot %lu: %lu KB code, globals at window +%lu (%lu B), %lu exports:",
                  static_cast<unsigned long> (h.slot - 1u),
                  static_cast<unsigned long> ((h.code_bytes + 1023u) >> 10),
                  static_cast<unsigned long> (h.win_off),
                  static_cast<unsigned long> (h.win_bytes),
                  static_cast<unsigned long> (h.nexports));
      for (unsigned k = 0u; k < h.nlibfiles && k < kMaxLibs; ++k)
        shprintf (" %s", h.libfiles[k].name);
      shprintf ("%s\n", h.nunits ? " (imports from other shared libraries)" : "");
      nu++;
    }
  if (nu == 0u)
    shprintf ("  (none)\n");
  shprintf ("  Cached apps with libraries:\n");
  unsigned na = 0u;
  for (unsigned i = 1u; s_dir_copy >= 0 && i < kFlashDirEntries; ++i)
    {
      flash_dir_ent e;
      std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
      if (!ent_valid (e) || e.kind != FK_APP || !obj_read (e, &h)
          || (h.nlibfiles == 0u && h.nunits == 0u))
        continue;
      shprintf ("  %-28s", h.name);
      if (h.slot)
        shprintf (" slot %lu, %lu shared", static_cast<unsigned long> (h.slot - 1u),
                  static_cast<unsigned long> (h.nunits));
      if (h.nlibfiles)
        {
          shprintf (", linked with it:");
          for (unsigned k = 0u; k < h.nlibfiles && k < kMaxLibs; ++k)
            shprintf (" %s", h.libfiles[k].name);
        }
      shprintf ("\n");
      na++;
    }
  if (na == 0u)
    shprintf ("  (none)\n");
  return fr >= 0 ? 0 : -1;
}

/* A data file of the app store, by name (the app API). */
static bool
flash_data_find (const char* name, uint32_t* addr, uint32_t* size)
{
  pool_tmp<flash_obj_hdr> ht;
  if (ht.p == nullptr)
    return false;
  flash_obj_hdr& h = *ht.p;
  s_flash_mtx.lock ();
  flash_dir_ent e;
  const bool    ok = flash_find_entry (name, &e, &h, nullptr) && h.kind == FK_DATA;
  if (ok)
    {
      *addr = kAppStoreBase + e.extent + h.data_off;
      *size = h.data_bytes;
    }
  s_flash_mtx.unlock ();
  return ok;
}

static const void*
sys_flash_map (const char* name, uint32_t* size)
{
  uint32_t addr = 0u, sz = 0u;
  if (!flash_data_find (name, &addr, &sz))
    return nullptr;
  if (size)
    *size = sz;
  return reinterpret_cast<const void*> (static_cast<uintptr_t> (addr));
}

/* A private VRAM view of a data file: read-only, or writable (a written
 * page is the process's own copy, which goes to swap when evicted; the
 * file in flash never changes). */
static void*
flash_mmap_for (proc_slot_t* p, const char* name, uint32_t* size, bool writable)
{
  uint32_t addr = 0u, sz = 0u;
  if (!p || !flash_data_find (name, &addr, &sz))
    return nullptr;
  if (size)
    *size = sz;
  void* r = tlb_mmap_in (&p->space, nullptr, sz, writable ? TLB_PROT_RW : TLB_PROT_READ,
                         TLB_MAP_PRIVATE | TLB_MAP_DIRECT | TLB_MAP_GUARD,
                         reinterpret_cast<const void*> (
                             static_cast<uintptr_t> (addr)),
                         0u);
  return r == TLB_MAP_FAILED ? nullptr : r;
}

static void*
sys_flash_mmap (const char* name, uint32_t* size)
{
  return flash_mmap_for (current_proc (), name, size, false);
}

static void*
sys_flash_mmap_rw (const char* name, uint32_t* size)
{
  return flash_mmap_for (current_proc (), name, size, true);
}

static void*
sys_overlay_load (const char* name)
{
#if CODE_ARENA_PAGES > 0
  return paged_overlay_load (current_proc (), name);
#else
  (void)name;
  return nullptr;
#endif
}

static int
run_shell_cmd (const char* line, bool echo_prompt)
{
  if (echo_prompt)
    shprintf (SHELL_PROMPT "%s\n", line);

  char buf[320]; /* spawn with process-slot names */
  std::snprintf (buf, sizeof (buf), "%s", line);

  char* argv[2u + kMaxProcSlots]; /* spawn b1 .. b<proc slots>, and one more */
  int   argc = 0;
  char* tok  = std::strtok (buf, " \t\r\n");
  while (tok && argc < static_cast<int> (2u + kMaxProcSlots))
    {
      argv[argc++] = tok;
      tok          = std::strtok (nullptr, " \t\r\n");
    }
  if (argc == 0)
    return 0;

  if (std::strcmp (argv[0], "help") == 0)
    {
      /* One command per line; each shprintf() call stays well inside its
       * 256-byte format buffer. */
      shprintf ("  Commands:\n");
      shprintf ("    uname\n");
      shprintf ("    arch\n");
      shprintf ("    ls\n");
      shprintf ("    cat <f>\n");
      shprintf ("    write <f> <txt>\n");
      shprintf ("    rm <f|*.LOG>\n");
      shprintf ("    echo <txt>\n");
      shprintf ("    rx <f> <sz>\n");
      shprintf ("    tx <f>\n");
      shprintf ("    free\n");
      shprintf ("    ps\n");
      shprintf ("    shm [rm <n>|clear]\n");
      shprintf ("    exec <bin>\n");
      shprintf ("    spawn <b1> [b2..]\n");
      shprintf ("    kill <pid|name|all> [...]\n");
      shprintf ("    wait\n");
      shprintf ("    mux [on|off]\n");
      shprintf ("    vtest\n");
      shprintf ("    codetest\n");
      shprintf ("    code [info|stats|limit <n>|evict <pid> [page]|reset]\n");
      shprintf ("    sdbench\n");
      shprintf ("    exit\n");
      shprintf ("    flash [ls|test|check|put <f> [name]|rm <name>|clear|evtest|pctest]\n");
      shprintf ("    bench <app> [runs]\n");
      shprintf ("    lib [ls|rm <name.lib>]\n");
      shprintf ("    memstat\n");
      return 0;
    }
  if (std::strcmp (argv[0], "memstat") == 0)
    {
      memstat_print ();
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
      shprintf ("  RP2350-UnixLite 0.3.0 %s %uMHz | flash %02x%02x%02x %u MB"
                " | SD %s %u.%02u MHz\n",
#if ROOT_RV
                g_core1_is_guest ? "hazard3-rv32+cortex-m33" : "hazard3-rv32 2-core SMP",
#else
                g_core1_is_guest ? "cortex-m33+hazard3-rv32" : "cortex-m33 2-core SMP",
#endif
                static_cast<unsigned> (app_cpu_hz () / 1000000u),
                static_cast<unsigned> (g_flash_jedec[0]),
                static_cast<unsigned> (g_flash_jedec[1]),
                static_cast<unsigned> (g_flash_jedec[2]),
                static_cast<unsigned> (g_flash_bytes >> 20),
#if defined(SD_PIO_SDIO) && SD_PIO_SDIO
                "PIO-SDIO 4-bit",
#else
                "SPI1",
#endif
                static_cast<unsigned> (g_sd_info.spi_hz / 1000000u),
                static_cast<unsigned> ((g_sd_info.spi_hz % 1000000u) / 10000u));
      return 0;
    }
  if (std::strcmp (argv[0], "ls") == 0)
    {
      unsigned lines = 0u;
      int      n     = fat32_list_root (&g_fs, ls_cb, &lines);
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
      int r = 0;
      for (int i = 1; i < argc; ++i) /* rm A.BIN B.BIN *.LOG */
        if (cmd_rm (argv[i]) != 0)
          r = -1;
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
    {
      return cmd_kill (argc, argv);
    }
  if (std::strcmp (argv[0], "wait") == 0)
    {
      return cmd_wait ();
    }
  if (std::strcmp (argv[0], "exec") == 0 && argc >= 2)
    {
      int slot = proc_find_free_slot ();
      if (slot < 0)
        {
          shprintf ("  exec: all %u process descriptors busy (use 'ps' / 'kill')\n",
                    kMaxProcSlots);
          return -1;
        }
      /* exec NAME [args...]: they become argv[1..] of main (argc, argv). */
      if (proc_spawn (static_cast<unsigned> (slot), argv[1], argc - 2, argv + 2) != 0)
        return -1;
      shprintf ("  started [pid=%lu arch=%s asid=%u] '%s' (running in background; 'kill %lu' to stop)\n",
                static_cast<unsigned long> (proc_at (slot)->pid),
                proc_at (slot)->is_guest ? GUEST_ARCH : NATIVE_ARCH,
                static_cast<unsigned> (proc_at (slot)->space.asid), argv[1],
                static_cast<unsigned long> (proc_at (slot)->pid));
      return 0;
    }
  if (std::strcmp (argv[0], "spawn") == 0 && argc >= 2)
    {
      /* Launch 1..max_procs ARM and/or RISC-V apps into free slots. */
      unsigned n        = static_cast<unsigned> (argc - 1);
      unsigned launched = 0u;
      for (unsigned i = 0u; i < n; ++i)
        {
          int slot = proc_find_free_slot ();
          if (slot < 0)
            {
              shprintf ("  spawn: all %u process descriptors busy after %u started\n",
                        kMaxProcSlots, launched);
              return (launched > 0u) ? 0 : -1;
            }
          /* spawn A B C: each starts with argv[0] only. */
          if (proc_spawn (static_cast<unsigned> (slot), argv[1u + i], 0, nullptr)
              != 0)
            return -1;
          shprintf ("  started [pid=%lu arch=%s asid=%u] '%s'\n",
                    static_cast<unsigned long> (proc_at (slot)->pid),
                    proc_at (slot)->is_guest ? GUEST_ARCH : NATIVE_ARCH,
                    static_cast<unsigned> (proc_at (slot)->space.asid),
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
    {
      return cmd_tx (argv[1]);
    }
  if (std::strcmp (argv[0], "sdbench") == 0)
    {
      if (!g_sd_info.ready || g_sd_info.swap_bytes < (512u << 10))
        {
          shprintf ("  sdbench: SD swap partition not ready\n");
          return -1;
        }
      /* Benchmark on the top 256 KB scratch tail of Partition 2 (outside the
       * active swap range), serialized cleanly under tlb_port_lock(). */
      /* Its two 4 KB buffers in a pool block (32-byte aligned) while it
       * runs: in .bss they took 8 KB from the RISC-V root's µOS++ heap. */
      struct bench_buf_t
      {
        uint32_t w[1024], r[1024];
      };
      pool_tmp<bench_buf_t> bb;
      if (!bb.p)
        {
          shprintf ("  sdbench: no 8 KB free in the SRAM pool\n");
          return -1;
        }
      uint32_t (&s_bench_w)[1024] = bb.p->w;
      uint32_t (&s_bench_r)[1024] = bb.p->r;
      constexpr uint32_t kPages   = 64u; /* 64 x 4 KB = 256 KB */
      uint32_t           base_lba = g_sd_info.swap_lba
                          + ((g_sd_info.swap_bytes - (256u << 10)) >> 9);
      uint32_t mhz = app_cpu_hz () / 1000000u;

      shprintf ("  sdbench: SD %s @ %u.%02u MHz (%u x 4 KB = 256 KB)...\n",
#if defined(SD_PIO_SDIO) && SD_PIO_SDIO
                "PIO-SDIO 4-bit",
#else
                "SPI1",
#endif
                static_cast<unsigned> (g_sd_info.spi_hz / 1000000u),
                static_cast<unsigned> ((g_sd_info.spi_hz % 1000000u) / 10000u),
                static_cast<unsigned> (kPages));

      uint64_t wr_cyc = 0u, rd_cyc = 0u;
      uint32_t bad = 0u, io_err = 0u;

      for (uint32_t p = 0u; p < kPages; ++p)
        {
          for (uint32_t i = 0u; i < 1024u; ++i)
            s_bench_w[i] = (p << 16) ^ (i * 0x9E3779B1u) ^ 0xA55A1234u;
          uint32_t s  = tlb_port_lock ();
          uint32_t t0 = app_cycles ();
          int      rc = tlb_sd_write_sectors (base_lba + p * 8u, 8u, s_bench_w);
          wr_cyc += static_cast<uint32_t> (app_cycles () - t0);
          tlb_port_unlock (s);
          if (rc != 0)
            io_err++;
        }

      for (uint32_t p = 0u; p < kPages; ++p)
        {
          std::memset (s_bench_r, 0, sizeof (s_bench_r));
          uint32_t s  = tlb_port_lock ();
          uint32_t t0 = app_cycles ();
          int      rc = tlb_sd_read_sectors (base_lba + p * 8u, 8u, s_bench_r);
          rd_cyc += static_cast<uint32_t> (app_cycles () - t0);
          tlb_port_unlock (s);
          if (rc != 0)
            io_err++;
          for (uint32_t i = 0u; i < 1024u; ++i)
            if (s_bench_r[i] != ((p << 16) ^ (i * 0x9E3779B1u) ^ 0xA55A1234u))
              bad++;
        }

      uint32_t wr_us  = static_cast<uint32_t> (wr_cyc / (mhz * kPages));
      uint32_t rd_us  = static_cast<uint32_t> (rd_cyc / (mhz * kPages));
      uint32_t wr_kbs = wr_us ? (4000000u / wr_us) : 0u;
      uint32_t rd_kbs = rd_us ? (4000000u / rd_us) : 0u;
      shprintf ("  SD 4 KB write : %4lu us/page  (%lu KB/s)\n",
                static_cast<unsigned long> (wr_us),
                static_cast<unsigned long> (wr_kbs));
      shprintf ("  SD 4 KB read  : %4lu us/page  (%lu KB/s) | err=%lu bad=%lu\n",
                static_cast<unsigned long> (rd_us),
                static_cast<unsigned long> (rd_kbs),
                static_cast<unsigned long> (io_err),
                static_cast<unsigned long> (bad));

      /* Compare with PSRAM: a 64 KB scratch block of the app area, through
       * its uncached alias, with the exact 32-bit DMA path
       * (tlb_mem_copy_fast) the swap tier uses. */
      uint8_t* blk = tlb_uos_psram_ok () ? blk_alloc (s_area, 64u * 1024u) : nullptr;
      if (blk != nullptr)
        {
          const uint32_t ba = static_cast<uint32_t> (reinterpret_cast<uintptr_t> (blk));
          xip_cache_clean_invalidate (ba, 64u * 1024u); /* no cached line left over */
          uint8_t* ps = reinterpret_cast<uint8_t*> (ba + 0x04000000u); /* uncached alias */
          uint32_t t0 = app_cycles ();
          for (uint32_t p = 0u; p < kPages; ++p)
            tlb_mem_copy_fast (ps + (p & 15u) * 4096u, s_bench_w, 4096u);
          uint32_t pw_us
              = static_cast<uint32_t> (app_cycles () - t0) / (mhz * kPages);
          uint32_t pbad = 0u;
          t0            = app_cycles ();
          for (uint32_t p = 0u; p < kPages; ++p)
            tlb_mem_copy_fast (s_bench_r, ps + (p & 15u) * 4096u, 4096u);
          uint32_t pr_us
              = static_cast<uint32_t> (app_cycles () - t0) / (mhz * kPages);
          for (uint32_t i = 0u; i < 1024u; ++i)
            if (s_bench_r[i] != s_bench_w[i])
              pbad++;
          uint32_t phz = tlb_uos_psram_hz ();
          shprintf ("  PSRAM DMA %u.%01uM: wr %lu us (%lu KB/s) | rd %lu us (%lu KB/s) | bad=%lu\n",
                    static_cast<unsigned> (phz / 1000000u),
                    static_cast<unsigned> ((phz % 1000000u) / 100000u),
                    static_cast<unsigned long> (pw_us),
                    static_cast<unsigned long> (pw_us ? 4000000u / pw_us : 0u),
                    static_cast<unsigned long> (pr_us),
                    static_cast<unsigned long> (pr_us ? 4000000u / pr_us : 0u),
                    static_cast<unsigned long> (pbad));
          if (pbad != 0u)
            bad += pbad;
          blk_free (s_area, blk);
        }
      else if (tlb_uos_psram_ok ())
        shprintf ("  PSRAM DMA: skipped (no 64 KB free in the app area)\n");
      return (io_err == 0u && bad == 0u) ? 0 : -2;
    }
  if (std::strcmp (argv[0], "lib") == 0)
    {
      s_code_store_mtx.lock ();
      const int r = cmd_lib (argc, argv);
      s_code_store_mtx.unlock ();
      return r;
    }
  if (std::strcmp (argv[0], "bench") == 0 && argc >= 2)
    return cmd_bench (argv[1], argc >= 3 ? static_cast<unsigned> (std::strtoul (argv[2], nullptr, 10)) : 3u);
  if (std::strcmp (argv[0], "flash") == 0)
    {
      s_code_store_mtx.lock ();
      const int r = cmd_flash (argc, argv);
      s_code_store_mtx.unlock ();
      return r;
    }
  if (std::strcmp (argv[0], "codetest") == 0)
    {
      return cmd_codetest ();
    }
  if (std::strcmp (argv[0], "code") == 0)
    return cmd_code (argc, argv);
  if (std::strcmp (argv[0], "vtest") == 0)
    {
      /* Test 16 MiB C++ new[]/delete[] + 16 MiB linker .vram_bss! */
      constexpr size_t kN = 4u << 20; /* 16 MiB floats */
      float*           a  = new float[kN];
      if (!a)
        return -1;
      a[0]      = 1.25f;
      a[kN - 1] = 99.5f;
      bool ok   = (a[0] == 1.25f && a[kN - 1] == 99.5f);
      delete[] a;

      g_kbuf_vram[0]              = 0x55AA1234u;
      g_kbuf_vram[(4u << 20) - 1] = 0xAA554321u;
      ok = ok && (g_kbuf_vram[0] == 0x55AA1234u)
           && (g_kbuf_vram[(4u << 20) - 1] == 0xAA554321u);
      tlb_madvise (g_kbuf_vram, sizeof (g_kbuf_vram), TLB_MADV_DONTNEED);
      shprintf ("  vtest: 16 MiB new float[4M]/delete[] + 16 MiB .vram_bss: %s\n",
                ok ? "OK" : "FAIL");
      return ok ? 0 : -1;
    }

  shprintf ("  unknown command '%s' (try 'help')\n", argv[0]);
  return -1;
}

#if INTERACTIVE_SHELL
/* Interactive UART0 PL011 shell with full VT100 arrow-key line editor &
 * 16-entry command history (Up/Down/Left/Right, Home/End, Backspace, Delete,
 * Ctrl-A/E/C/L). */
static void
redraw_line (const char* line, unsigned len, unsigned cursor)
{
  char     buf[160];
  unsigned pos = static_cast<unsigned> (
      std::snprintf (buf, sizeof (buf), "\r\x1b[K" SHELL_PROMPT));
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
  constexpr uint32_t kUart0Dr  = 0x40070000u;
  constexpr uint32_t kUart0Fr  = 0x40070018u;
  constexpr uint32_t kFrRxfe   = 1u << 4;
  constexpr unsigned kHistMax  = 16u;
  constexpr unsigned kLineMax  = 118u;

  static char hist[kHistMax][kLineMax + 1u];
  unsigned    hist_count = 0u;

  /* Drain any stale boot garbage from RX FIFO. */
  while ((rp2350::reg (kUart0Fr) & kFrRxfe) == 0u)
    {
      uint32_t sink = rp2350::reg (kUart0Dr);
      (void)sink;
    }

  shprintf ("\nInteractive shell ready on UART0 (115200 8N1). Type 'help'.\n");
  char line[kLineMax + 1u];

  for (;;)
    {
      unsigned len      = 0u;
      unsigned cursor   = 0u;
      int      hist_pos = static_cast<int> (hist_count);
      line[0]           = '\0';
      shprintf (SHELL_PROMPT);

      for (;;)
        {
          char c = uart0_getc_shell ();

          if (c == '\r' || c == '\n')
            {
              shprintf ("\n");
              line[len] = '\0';
              break;
            }
          if (c == 0x03) /* Ctrl-C: cancel line */
            {
              shprintf ("^C\n");
              len       = 0u;
              cursor    = 0u;
              line[0]   = '\0';
              break;
            }
          if (c == 0x0C) /* Ctrl-L: clear screen & redraw */
            {
              shprintf ("\x1b[2J\x1b[H");
              redraw_line (line, len, cursor);
              continue;
            }
          if (c == 0x01) /* Ctrl-A: Home */
            {
              if (cursor > 0u)
                {
                  shprintf ("\x1b[%uD", cursor);
                  cursor = 0u;
                }
              continue;
            }
          if (c == 0x05) /* Ctrl-E: End */
            {
              if (cursor < len)
                {
                  shprintf ("\x1b[%uC", len - cursor);
                  cursor = len;
                }
              continue;
            }
          if (c == 0x08 || c == 0x7F) /* Backspace */
            {
              if (cursor > 0u)
                {
                  std::memmove (&line[cursor - 1u], &line[cursor],
                                len - cursor);
                  cursor--;
                  len--;
                  line[len] = '\0';
                  redraw_line (line, len, cursor);
                }
              continue;
            }
          if (c == 0x1B) /* ANSI / VT100 escape sequence */
            {
              char c1 = uart0_getc ();
              if (c1 == '[' || c1 == 'O')
                {
                  char c2 = uart0_getc ();
                  if (c2 == 'D') /* Left arrow */
                    {
                      if (cursor > 0u)
                        {
                          cursor--;
                          shprintf ("\x1b[D");
                        }
                    }
                  else if (c2 == 'C') /* Right arrow */
                    {
                      if (cursor < len)
                        {
                          cursor++;
                          shprintf ("\x1b[C");
                        }
                    }
                  else if (c2 == 'A') /* Up arrow: older history */
                    {
                      int min_h = (hist_count > kHistMax)
                                      ? static_cast<int> (hist_count - kHistMax)
                                      : 0;
                      if (hist_count > 0u && hist_pos > min_h)
                        {
                          hist_pos--;
                          unsigned idx = static_cast<unsigned> (hist_pos)
                                         % kHistMax;
                          std::snprintf (line, sizeof (line), "%s", hist[idx]);
                          len    = static_cast<unsigned> (std::strlen (line));
                          cursor = len;
                          redraw_line (line, len, cursor);
                        }
                    }
                  else if (c2 == 'B') /* Down arrow: newer history */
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
                              unsigned idx = static_cast<unsigned> (hist_pos)
                                             % kHistMax;
                              std::snprintf (line, sizeof (line), "%s",
                                             hist[idx]);
                              len = static_cast<unsigned> (std::strlen (line));
                            }
                          cursor = len;
                          redraw_line (line, len, cursor);
                        }
                    }
                  else if (c2 == 'H') /* Home */
                    {
                      if (cursor > 0u)
                        {
                          shprintf ("\x1b[%uD", cursor);
                          cursor = 0u;
                        }
                    }
                  else if (c2 == 'F') /* End */
                    {
                      if (cursor < len)
                        {
                          shprintf ("\x1b[%uC", len - cursor);
                          cursor = len;
                        }
                    }
                  else if (c2 == '3') /* Delete: ESC [ 3 ~ */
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
                  else if (c2 == '1' || c2 == '4') /* Home/End: ESC [ 1/4 ~ */
                    {
                      (void)uart0_getc ();
                      if (c2 == '1' && cursor > 0u)
                        {
                          shprintf ("\x1b[%uD", cursor);
                          cursor = 0u;
                        }
                      else if (c2 == '4' && cursor < len)
                        {
                          shprintf ("\x1b[%uC", len - cursor);
                          cursor = len;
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
                  std::memmove (&line[cursor + 1u], &line[cursor],
                                len - cursor);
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
          /* Save non-duplicate command in history ring buffer. */
          bool dup = (hist_count > 0u)
                     && (std::strcmp (hist[(hist_count - 1u) % kHistMax], line)
                         == 0);
          if (!dup)
            {
              std::snprintf (hist[hist_count % kHistMax], kLineMax + 1u, "%s",
                             line);
              hist_count++;
            }
          s_shell_typed = true;
          (void)run_shell_cmd (line, false);
          s_shell_typed = false;
        }
    }
}
#endif

/* -------------------------------------------------------------------------
 * os_main
 * ------------------------------------------------------------------------- */

int
os_main (int argc, char* argv[])
{
  (void)argc;
  (void)argv;
#if INTERACTIVE_SHELL
  tlb_uos_set_semihosting (false);
  /* Let OpenOCD release the probe and host term.py/mux.py open /dev/ttyACM0
   * before the fast (~6 s) 71-check boot log floods the XV-Link UART bridge
   * (XV-Link's internal 512-byte CDC RX ring latches a 512 B lag if overflowed
   * while /dev/ttyACM0 is closed). */
  os::rtos::sysclock.sleep_for (2000u);
#endif

  aprintf ("\n================================================================\n");
  aprintf ("  RP2350-UnixLite -- " ROOT_NAME " ROOT (2x " NATIVE_CPU ", 250 MHz)\n");
  aprintf ("  apps: " NATIVE_ARCH " native (SMP, any core) + " GUEST_ARCH
           " (Core 1 switched to " GUEST_CPU ")\n");
  aprintf ("  µOS++ IIIe SMP + libtlb_smmu + FAT32\n");
  aprintf ("================================================================\n");

  g_shell_thread = os::rtos::scheduler::current_thread_[port_cpu_id ()];
#if ELF_NATIVE_RT
  uos_api_init (); /* the µOS++ API of apps: their memory resource */
#endif
#if ROOT_RV
  os_eh_frames_init (); /* the kernel's unwind tables, for apps' exceptions */
#endif

  tlb_uos_cfg_t cfg;
  std::memset (&cfg, 0, sizeof (cfg));
  cfg.frames                = s_sram;
  cfg.nframes               = kArenaFrames;
#ifndef UNIX_SWAP_KIND
#define UNIX_SWAP_KIND TLB_SWAP_TIERED
#endif
  cfg.swap_kind             = UNIX_SWAP_KIND;
  cfg.clean_sd_swap         = true;  /* always clean microSD swap at boot! */
  cfg.malloc_vram_threshold = 8192u; /* malloc/new >= 8 KB -> 256 MB VRAM */
  tlb_sd_info_t sd;
  int           rc;

#if ROOT_RV
  /* The RISC-V root runs its code from XIP flash: bring up PSRAM (QMI direct
   * mode) and the SD swap before Core 1 starts fetching from flash. */
  rc = tlb_uos_smp_init (&cfg, &sd);
  tlb_uos_smp_launch_core1 ();
#else
  /* The ARM root runs from SRAM: Core 1 first, then PSRAM + SD swap. */
  tlb_uos_smp_launch_core1 ();
  rc = tlb_uos_smp_init (&cfg, &sd);
#endif
  /* µOS++ creates main() pinned to Core 0 (os-main.cpp); with Core 1 up the
   * shell is an ordinary SMP thread like every other one. */
  g_shell_thread->cpu_affinity (0x3u);
  /* The arena: the TLB's floor, then the frames under the pool blocks
   * taken before the TLB was up. */
  tlb_frames_set_min (kFloorFrames);
  {
    blk_area_t& a = pool ();
    blk_guard   g{ a };
    for (unsigned i = 0u; i < a.n; ++i)
      {
        uint32_t f, nf;
        blk_pages (a.v[i].off, a.v[i].len, &f, &nf);
        (void)tlb_frames_lend (f, nf);
      }
  }

  g_sd_info = sd;
  check (rc == TLB_OK, "tlb_uos_smp_init (256 MB VRAM + 1 GB SD swap cleaned)");
  if (rc != TLB_OK)
    {
      aprintf ("FATAL: tlb_uos_smp_init failed (%d)\nRESULT: FAIL\n", rc);
      app_exit (1);
    }
  /* The flash app store (steps 3 to 5): Core 1 is up, so flash writes can
   * park it. Reads the directory and reserves the cached apps' globals
   * blocks in the PSRAM app area. */
  s_flash_ready = true;
  flash_identify ();
  {
    const uint32_t store_end = kAppStoreBase - MU_FLASH_XIP_BASE + kAppStoreBytes;
    aprintf ("Flash: JEDEC %02x %02x %02x, %u MB%s\n",
             static_cast<unsigned> (g_flash_jedec[0]),
             static_cast<unsigned> (g_flash_jedec[1]),
             static_cast<unsigned> (g_flash_jedec[2]),
             static_cast<unsigned> (g_flash_bytes >> 20),
             g_flash_bytes == 0u ? " (size unknown)" : "");
    if (g_flash_bytes != 0u && store_end > g_flash_bytes)
      {
        aprintf ("Flash: the app store (to %u MB) does not fit in this chip: no store\n",
                 static_cast<unsigned> (store_end >> 20));
        s_flash_ready = false;
      }
  }
  flash_store_init (true);
  if (tlb_uos_psram_ok ())
    {
      uint32_t phz = tlb_uos_psram_hz ();
      aprintf ("Storage: SD %s @ %u.%02u MHz + " PSRAM_SWAP_MB_STR " PSRAM DMA @ %u.%01u MHz\n",
#if defined(SD_PIO_SDIO) && SD_PIO_SDIO
               "PIO-SDIO 4-bit",
#else
               "SPI1",
#endif
               static_cast<unsigned> (sd.spi_hz / 1000000u),
               static_cast<unsigned> ((sd.spi_hz % 1000000u) / 10000u),
               static_cast<unsigned> (phz / 1000000u),
               static_cast<unsigned> ((phz % 1000000u) / 100000u));
    }
  else
    {
      aprintf ("Storage: SD %s @ %u.%02u MHz + SD-only swap\n",
#if defined(SD_PIO_SDIO) && SD_PIO_SDIO
               "PIO-SDIO 4-bit",
#else
               "SPI1",
#endif
               static_cast<unsigned> (sd.spi_hz / 1000000u),
               static_cast<unsigned> ((sd.spi_hz % 1000000u) / 10000u));
    }

  /* Core 0 RPC proxy thread for the Core 1 guest (idle until a guest app). */
  {
    thread::attributes attr  = thread::initializer;
    attr.th_stack_address    = s_guest_proxy_stack;
    attr.th_stack_size_bytes = sizeof (s_guest_proxy_stack);
    g_guest_proxy_thread
        = new thread ("guest-proxy", guest_proxy_func, nullptr, attr);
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

  /* Install factory PIC apps & README onto real FAT32 Partition 1. */
  const char* readme
      = "RP2350-UnixLite on Waveshare RP2350-PiZero (2x " NATIVE_CPU " SMP + libtlb_smmu)\n";
  check (fat32_write_file (&g_fs, "README.TXT", readme,
                           static_cast<uint32_t> (std::strlen (readme)))
             == 0,
         "install /README.TXT onto FAT32");
  /* The apps chosen at build time (CMake APPS / EXTRA_APPS, shell.sh
   * --apps / --app), rewritten at every boot. */
  aprintf ("Installed apps (%u):", SEED_NAPPS);
  for (unsigned i = 0u; i != SEED_NAPPS; ++i) /* != : no warning when 0 */
    {
      const seed_app_t& sa = g_seed_apps[i];
      bool ok = fat32_write_file (&g_fs, sa.name, sa.data, sa.size) == 0;
      check (ok, "install a built-in app onto FAT32");
      aprintf ("%s %s (%lu B)%s", (i % 4u) ? "," : "\n ", sa.name,
               static_cast<unsigned long> (sa.size), ok ? "" : " [WRITE FAILED]");
    }
#if ROOT_RV
  aprintf ("\nGuest supervisor: %u B\n\n",
           static_cast<unsigned> (sizeof (GUEST_SUP_BIN)));
#else
  aprintf ("\nGuest supervisor: %u B in SRAM, %u B in flash (its C++ runtime)\n\n",
           static_cast<unsigned> (sizeof (GUEST_SUP_BIN)),
           static_cast<unsigned> (sizeof (g_seed_rv_sup_xip_bin)));
  check (reinterpret_cast<uintptr_t> (g_seed_rv_sup_xip_bin) == RV_SUP_XIP_BASE,
         "rv_sup: its flash part is where it was linked for (unix.ld)");
#endif

  /* µOS++ SMP: unpinned threads use both CPUs. */
  check (sched_spin_test () == 3u,
         "sched: 2 busy unpinned threads spread over CPU 0 and CPU 1");

  /* The flash writer (step 3) and the code cache / data files (steps 4-5). */
  check (run_shell_cmd ("flash test") == 0,
         "flash: erase/program/read back the app store's scratch sector");
  check (flash_check () == 0,
         "flash: the store is consistent (entries, headers, extents, data CRCs; after a power cut too)");
  {
    /* The JEDEC id read at boot: a real manufacturer, a known size that
     * holds the store, and the same id read again. */
    uint8_t first[3];
    std::memcpy (first, g_flash_jedec, 3u);
    flash_identify ();
    check (first[0] != 0x00u && first[0] != 0xFFu && g_flash_bytes != 0u
               && g_flash_bytes >= kAppStoreBase - MU_FLASH_XIP_BASE + kAppStoreBytes
               && std::memcmp (first, g_flash_jedec, 3u) == 0,
           "flash: JEDEC id read (0x9F), size known, holds the store, read twice the same");
  }
  /* Run an app to its end; its exit code (-999: it did not start). */
  auto app_rc     = [] (const char* app) { return app_run_rc (app); };
  auto app_rc_args = [] (const char* app, const char* args) { return app_run_rc (app, args); };
  auto file_load  = [] (const char* name, uint32_t extra, uint32_t* n) {
    return file_load_blk (name, extra, n);
  };
  auto file_store = [] (const char* name, const uint8_t* b, uint32_t n) {
    return file_store_blk (name, b, n);
  };
  if (need (7, "flash code cache", { "calc-arm.elf" }))
    {
      /* The self-test leaves calc-arm.elf cached: the next boot of the
       * same image (a reset, a power cycle) must find it. */
      if (cache_current ("calc-arm.elf", 40u))
        {
          const uint32_t h0 = g_cache_hits;
          check (run_shell_cmd ("exec calc-arm.elf") == 0 && run_shell_cmd ("wait") == 0
                     && g_cache_hits > h0,
                 "flash cache: a hit for calc-arm.elf, cached by an earlier boot of this image");
        }
      else
        {
          s_skip++;
          aprintf ("  [SKIP] flash cache: a hit after a reboot: calc-arm.elf is not "
                   "cached yet (the first boot of this image)\n");
        }
      (void)run_shell_cmd ("flash rm calc-arm.elf");
      const uint32_t h0 = g_cache_hits, m0 = g_cache_misses;
      check (run_shell_cmd ("exec calc-arm.elf") == 0,
             "flash cache: the first exec links and caches calc-arm.elf");
      check (run_shell_cmd ("wait") == 0, "flash cache: the cached app runs");
      check (g_cache_misses > m0, "flash cache: the first exec was a miss");
      check (run_shell_cmd ("exec calc-arm.elf") == 0,
             "flash cache: the second exec finds the entry");
      check (run_shell_cmd ("wait") == 0,
             "flash cache: the app runs from flash");
      check (g_cache_hits > h0, "flash cache: the second exec was a hit");
      /* calc-arm.elf stays cached, for the next boot's first check. */
    }
  /* A changed app file: another key, so a miss that replaces the entry. A
   * copy of calc-arm.elf, then the same with 4 bytes appended (past the
   * ELF's sections: the loader does not read them). */
  if (need (4, "flash cache: a changed file", { "calc-arm.elf" }))
    {
      uint32_t n  = 0u;
      uint8_t* b  = file_load ("calc-arm.elf", 4u, &n);
      bool     ok = b != nullptr && file_store ("chg-arm.elf", b, n);
      (void)run_shell_cmd ("flash rm chg-arm.elf");
      uint32_t m0 = g_cache_misses;
      check (ok && run_shell_cmd ("exec chg-arm.elf") == 0 && run_shell_cmd ("wait") == 0
                 && g_cache_misses > m0,
             "flash cache: chg-arm.elf (a copy of calc-arm.elf) is a miss, cached");
      if (b != nullptr)
        std::memcpy (b + n, "CHG!", 4u);
      ok = b != nullptr && file_store ("chg-arm.elf", b, n + 4u);
      m0                = g_cache_misses;
      const uint32_t h0 = g_cache_hits;
      check (ok && run_shell_cmd ("exec chg-arm.elf") == 0 && run_shell_cmd ("wait") == 0
                 && g_cache_misses > m0 && g_cache_hits == h0,
             "flash cache: chg-arm.elf changed (4 bytes more): a miss, cached again");
      unsigned      idx[4];
      flash_dir_ent ents[4];
      check (cache_same_name ("chg-arm.elf", 0u, flash_dir_ent{}, idx, ents, 4u) == 1u,
             "flash cache: the changed file's old entry was dropped (one entry left)");
      const uint32_t h1 = g_cache_hits;
      check (run_shell_cmd ("exec chg-arm.elf") == 0 && run_shell_cmd ("wait") == 0
                 && g_cache_hits > h1,
             "flash cache: the new entry is a hit");
      (void)run_shell_cmd ("flash rm chg-arm.elf");
      s_fs_mtx.lock ();
      fat32_remove_file (&g_fs, "chg-arm.elf");
      s_fs_mtx.unlock ();
      if (b != nullptr)
        blk_free (pool (), b);
    }
  /* A changed library: the entry records each library file's size and
   * CRC, so the next exec is a miss. The root's own ISA (native). */
#if ROOT_RV
#define CHG_APP "pc-prov-cons-riscv.elf"
#define CHG_LIB "prov-riscv.lib"
#define CHG_LIB2 "cons-riscv.lib"
#else
#define CHG_APP "pc-prov-cons-arm.elf"
#define CHG_LIB "prov-arm.lib"
#define CHG_LIB2 "cons-arm.lib"
#endif
  if (need (6, "flash cache: a changed library; lib ls / lib rm", { CHG_APP, CHG_LIB, CHG_LIB2 }))
    {
      uint32_t n = 0u;
      uint8_t* b = file_load (CHG_LIB, 4u, &n);
      check (b != nullptr && app_rc (CHG_APP) == 0,
             "flash cache: " CHG_APP " runs (cached)");
      bool ok = false;
      if (b != nullptr)
        {
          std::memcpy (b + n, "CHG!", 4u);
          ok = file_store (CHG_LIB, b, n + 4u);
        }
      uint32_t       m0 = g_cache_misses;
      const uint32_t h0 = g_cache_hits;
      check (ok && app_rc (CHG_APP) == 0 && g_cache_misses > m0 && g_cache_hits == h0,
             "flash cache: " CHG_LIB " changed: " CHG_APP " is a miss, cached again");
      const uint32_t h1 = g_cache_hits;
      check (ok && app_rc (CHG_APP) == 0 && g_cache_hits > h1,
             "flash cache: then a hit");
      ok = b != nullptr && file_store (CHG_LIB, b, n);
      m0 = g_cache_misses;
      check (ok && app_rc (CHG_APP) == 0 && g_cache_misses > m0,
             "flash cache: " CHG_LIB " restored: a miss again");
      if (b != nullptr)
        blk_free (pool (), b);
      /* lib ls / lib rm: CHG_APP is cached, linked with CHG_LIB. */
      unsigned users[8];
      check (run_shell_cmd ("lib ls") == 0 && lib_users (CHG_LIB, users, 8u) >= 1u,
             "lib ls; " CHG_APP " is cached, linked with " CHG_LIB);
      check (run_shell_cmd ("lib rm " CHG_LIB) == 0 && lib_users (CHG_LIB, users, 8u, true) == 0u
                 && !cache_current (CHG_APP, ROOT_RV ? 243u : 40u),
             "lib rm " CHG_LIB ": no cached app linked with it is left");
    }
#undef CHG_APP
#undef CHG_LIB
#undef CHG_LIB2
  /* A big app: code over 24 KB, file over 40 KB (big/: 1,000 functions
   * and a 16 KB table), native and as a guest, from the flash cache. */
#if ROOT_RV
#define BIG_NATIVE "big-riscv.elf"
#else
#define BIG_NATIVE "big-arm.elf"
#endif
  if (need (3, "a big app", { "big-arm.elf", "big-riscv.elf" }))
    {
      check (app_rc ("big-arm.elf") == 0,
             "big-arm.elf: a big app (code > 24 KB, file > 40 KB) runs (2 checks)");
      check (app_rc ("big-riscv.elf") == 0,
             "big-riscv.elf: a big app (code > 24 KB, file > 40 KB) runs (2 checks)");
      const uint32_t h0 = g_cache_hits;
      check (app_rc (BIG_NATIVE) == 0 && g_cache_hits > h0,
             BIG_NATIVE ": run again from the flash cache (a hit)");
    }
#undef BIG_NATIVE
  /* UNIX_CODE_IN_SRAM: loaded whole into the SRAM pool, never cached. */
  if (need (3, "code in SRAM", { "insram-arm.elf", "insram-riscv.elf" }))
    {
      const uint32_t m0 = g_cache_misses, h0 = g_cache_hits;
      check (app_rc ("insram-arm.elf") == 0,
             "insram-arm.elf: UNIX_CODE_IN_SRAM, its code and globals in SRAM (4 checks)");
      check (app_rc ("insram-riscv.elf") == 0,
             "insram-riscv.elf: UNIX_CODE_IN_SRAM, its code and globals in SRAM (4 checks)");
      check (g_cache_misses == m0 && g_cache_hits == h0
                 && !cache_current ("insram-arm.elf", 40u)
                 && !cache_current ("insram-riscv.elf", 243u),
             "code in SRAM: neither app was looked up in or added to the flash cache");
    }
  /* Data files seen by apps: sys_flash_map (an XIP pointer) and
   * sys_flash_mmap / sys_flash_mmap_rw (VRAM views, read-only and
   * copy-on-write), native and as a guest. */
  if (need (5, "flash data files", { "fmap-arm.elf", "fmap-riscv.elf" }))
    {
      constexpr uint32_t kFmapSize = 10000u; /* as in fmap.c */
      uint8_t*           b         = blk_alloc (pool (), kFmapSize);
      bool               ok        = b != nullptr;
      if (ok)
        {
          for (uint32_t i = 0u; i < kFmapSize; ++i)
            b[i] = static_cast<uint8_t> (i * 13u + 5u);
          ok = file_store ("FMAP.DAT", b, kFmapSize);
          blk_free (pool (), b);
        }
      check (ok && run_shell_cmd ("flash put FMAP.DAT FMAP.DAT") == 0,
             "flash: FMAP.DAT (10,000 B) stored as a data file");
      check (app_rc ("fmap-arm.elf") == 0,
             "fmap-arm.elf: sys_flash_map, sys_flash_mmap, sys_flash_mmap_rw on FMAP.DAT (16 checks)");
      check (app_rc ("fmap-riscv.elf") == 0,
             "fmap-riscv.elf: sys_flash_map, sys_flash_mmap, sys_flash_mmap_rw on FMAP.DAT (16 checks)");
      check (run_shell_cmd ("flash rm FMAP.DAT") == 0, "flash: FMAP.DAT dropped");
      uint32_t sz = 0u;
      check (sys_flash_map ("FMAP.DAT", &sz) == nullptr,
             "flash: sys_flash_map finds no FMAP.DAT after flash rm");
      s_fs_mtx.lock ();
      fat32_remove_file (&g_fs, "FMAP.DAT");
      s_fs_mtx.unlock ();
    }
  aprintf ("  flash: freeze so far: longest XIP-off call %lu us, longest Core 1 park %lu us\n",
           static_cast<unsigned long> (g_xipoff_max_us),
           static_cast<unsigned long> (g_freeze_max_us));
  check (run_shell_cmd ("flash put README.TXT README.TXT") == 0,
         "flash: a data file is stored in the app store");
  check (run_shell_cmd ("flash rm README.TXT") == 0,
         "flash: the data file is dropped");

  /* Run automated Unix-Lite OS verification session. */
  check (run_shell_cmd ("uname") == 0, "cmd: uname");
  check (run_shell_cmd ("ls") == 0, "cmd: ls");
  check (run_shell_cmd ("cat README.TXT") == 0, "cmd: cat README.TXT");
  check (run_shell_cmd ("write NOTE.TXT Hello_from_RP2350_FAT32!") == 0,
         "cmd: write NOTE.TXT");
  check (run_shell_cmd ("cat NOTE.TXT") == 0, "cmd: cat NOTE.TXT");
  check (run_shell_cmd ("rm NOTE.TXT") == 0, "cmd: rm NOTE.TXT");
  /* rm with a wildcard: two files go, a third with another extension stays. */
  {
    bool ok = fat32_write_file (&g_fs, "RMT1.TMP", "1", 1u) == 0
              && fat32_write_file (&g_fs, "RMT2.TMP", "2", 1u) == 0
              && fat32_write_file (&g_fs, "RMT3.KEP", "3", 1u) == 0;
    ok      = ok && run_shell_cmd ("rm *.tmp") == 0;
    uint32_t got = 0u;
    char     b[2];
    ok = ok && fat32_read_file (&g_fs, "RMT1.TMP", b, sizeof b, &got) != 0
         && fat32_read_file (&g_fs, "RMT2.TMP", b, sizeof b, &got) != 0
         && fat32_read_file (&g_fs, "RMT3.KEP", b, sizeof b, &got) == 0;
    fat32_remove_file (&g_fs, "RMT3.KEP");
    check (ok, "cmd: rm *.tmp (wildcard: the 2 .TMP files go, RMT3.KEP stays)");
  }
  if (need (3, "exec/wait " N_HELLO, { N_HELLO }))
    {
      check (run_shell_cmd ("exec " N_HELLO) == 0,
             "cmd: exec /" N_HELLO " (non-blocking background launch)");
      check (run_shell_cmd ("wait") == 0,
             "cmd: wait (" N_HELLO " completes & auto-reaps)");
      check (run_shell_cmd ("cat " N_HELLO_LOG) == 0,
             "cmd: cat /" N_HELLO_LOG " (written by userland PIC app!)");
    }
  if (need (3, "exec/wait " N_QUIET, { N_QUIET }))
    {
      check (run_shell_cmd ("exec " N_QUIET) == 0,
             "cmd: exec /" N_QUIET " (headless no-terminal app -> writes /XXX.TXT)");
      check (run_shell_cmd ("wait") == 0, "cmd: wait (" N_QUIET " completes cleanly)");
      check (run_shell_cmd ("cat XXX.TXT") == 0,
             "cmd: cat /XXX.TXT (contains 'done!' from headless app)");
    }
  if (need (2, "keyboard " N_CASE, { N_CASE }))
    {
      check (run_shell_cmd ("exec " N_CASE) == 0,
             "cmd: exec /" N_CASE " (interactive swap-case keyboard app)");
      sysclock.sleep_for (40);
      proc_inject_rx_str (N_CASE, "Hello RP2350!\r");
      sysclock.sleep_for (80);
      check (run_shell_cmd ("kill " N_CASE) == 0,
             "cmd: kill " N_CASE " (cleanly exits interactive keyboard app)");
    }
  /* C++ .ELF apps (docs/cpp_apps_design.md): the loader, constructors and
   * destructors, new/delete, virtual calls (CPPDEMO, step 1); exceptions
   * and RTTI (CPPEH, step 2). Each app checks itself and returns the
   * number of its failed checks. Native on the ARM root; on the RISC-V
   * root a guest on Core 1, with arm_sup's C++ runtime. */
  auto elf_app_test = [&] (const char* name, const char* what) {
    char cmd[80];
    std::snprintf (cmd, sizeof cmd, "exec %s", name);
    char msg[128];
    std::snprintf (msg, sizeof msg, "cmd: exec /%s (C++ .ELF app, loaded and linked by scl::reloc)", name);
    check (run_shell_cmd (cmd) == 0, msg);
    proc_slot_t* cp = nullptr; /* by name: it may be reaped already */
    for (unsigned i = 0u; i < kMaxProcSlots; ++i)
      if (std::strcmp (proc_at (i)->name, name) == 0)
        cp = proc_at (i);
    for (unsigned t = 0u; cp && cp->active && !cp->done && t < 1000u; ++t)
      sysclock.sleep_for (5);
    int rc = cp ? cp->exit_code : -999;
    std::snprintf (msg, sizeof msg, "%s: its C++ checks pass (%s; exit 0)", name, what);
    check (run_shell_cmd ("wait") == 0 && rc == 0, msg);
  };
  if (need (2, "C++ .ELF app cppdemo-arm.elf", { "cppdemo-arm.elf" }))
    elf_app_test ("cppdemo-arm.elf", "globals, new/delete, virtual");
  if (need (2, "C++ .ELF app cppeh-arm.elf", { "cppeh-arm.elf" }))
    elf_app_test ("cppeh-arm.elf", "exceptions, RTTI");
#if !ROOT_RV
  /* The µOS++ API from an app (UOSAPI, ARM root, native only): mutexes,
   * semaphores, event flags, a message queue, the clock, the C API and
   * threads, linked at exec against the generated µOS++ export table. It
   * exits with a thread and a timer running: the OS ends them, and its
   * µOS++ objects were in its own memory, so the OS heap is as before. */
  if (need (4, "µOS++ API app uosapi-arm.elf", { "uosapi-arm.elf" }))
    {
      const std::size_t os_heap = s_app_uos_res.os_res->allocated_bytes ();
      elf_app_test ("uosapi-arm.elf", "the µOS++ API: sync objects, clock, C API, threads");
      check (s_app_uos_res.os_res->allocated_bytes () == os_heap,
             "uosapi-arm.elf: the OS heap is as before (its µOS++ objects and stacks were on its heap)");
      bool left = false;
      for (unsigned i = 0u; i < kMaxProcSlots; ++i)
        for (unsigned t = 2u; t < kMaxThreadsPerProc; ++t)
          left = left || proc_at (i)->th[t] != nullptr;
      check (!left, "uosapi-arm.elf: the thread it left running was killed and left the process");
    }
#endif
  /* Libraries (tests/rp2350-unix-mixt/libs, docs/libraries.md): a test
   * app calls functions it does not define; exec finds the .lib files on
   * the card that define them (and what those import), and links them.
   * Only the app file is needed here: a missing library is the exec's
   * failure ("symbol not found"). The app returns its failed checks. */
  auto lib_test = [&] (const char* app) {
    char what[64];
    std::snprintf (what, sizeof what, "libraries %s", app);
    if (!need (3, what, { app }))
      return;
    uint32_t at = 0u;
    s_area_mtx.lock ();
    const uint32_t gap0 = blk_largest_l (s_area, &at);
    s_area_mtx.unlock ();
    char cmd[80], msg[128];
    std::snprintf (cmd, sizeof cmd, "exec %s", app);
    std::snprintf (msg, sizeof msg, "cmd: exec /%s (its imports found in .lib files, loaded as one group)", app);
    check (run_shell_cmd (cmd) == 0, msg);
    proc_slot_t* lp = nullptr; /* by name: it may be reaped already */
    for (unsigned i = 0u; i < kMaxProcSlots; ++i)
      if (std::strcmp (proc_at (i)->name, app) == 0)
        lp = proc_at (i);
    for (unsigned t = 0u; lp && lp->active && !lp->done && t < 1000u; ++t)
      sysclock.sleep_for (5);
    const int rc = lp ? lp->exit_code : -999;
    std::snprintf (msg, sizeof msg, "%s: its checks of the libraries pass (exit 0)", app);
    check (run_shell_cmd ("wait") == 0 && rc == 0, msg);
    s_area_mtx.lock ();
    const uint32_t gap1 = blk_largest_l (s_area, &at);
    s_area_mtx.unlock ();
    std::snprintf (msg, sizeof msg, "%s: the app area is as before (the libraries' code left with it)", app);
    check (gap1 == gap0, msg);
  };
  /* Both ISAs on both roots: the root's natively, the other's as guests
   * on Core 1 (their libraries are of their ISA too). A guest gets its
   * math (log, sinf, ...) from m-ISA.lib, a native app from the OS. */
  lib_test ("myl-fmif-myl1-myl2-riscv.elf");
  lib_test ("pc-prov-cons-riscv.elf");
  lib_test ("myl-fmif-myl1-myl2-arm.elf");
  lib_test ("pc-prov-cons-arm.elf");
  lib_test ("cyc-fmif-c1-c2-cpp3-arm.elf");
  lib_test ("eh-cppeh-ehx-arm.elf");
  lib_test ("sh-cppsh-arm.elf");
  /* The same C++ libraries for RISC-V: its runtime is the RISC-V root's
   * own, or rv_sup's on the ARM root; exceptions unwind with the frame
   * tables each module registers (crtbegin-rv.o). */
  lib_test ("cyc-fmif-c1-c2-cpp3-riscv.elf");
  lib_test ("eh-cppeh-ehx-riscv.elf");
  lib_test ("sh-cppsh-riscv.elf");
  /* An app with exceptions that ends the hard way, without its
   * destructors: an uncaught exception, then out of memory in new. Its
   * modules' unwind tables are still registered (RISC-V: by crtbegin, in
   * the OS's per-process list or rv_sup's per-task one), and libgcc's
   * record of each lies in the module's globals: the OS / rv_sup must drop
   * them before the memory is reused, or the next throw walks a broken
   * list. So: the hard end, then another app in the same slot (its
   * globals over the old ones), then the app normally (it throws). */
  auto eh_hard_end = [&] (const char* app, const char* other) {
    char what[80], msg[160];
    std::snprintf (what, sizeof what, "C++ hard end %s", app);
    if (!need (std::strstr (app, ROOT_RV ? "-arm.elf" : "-riscv.elf") ? 7 : 6, what,
               { app, other }))
      return;
    const bool guest = std::strstr (app, ROOT_RV ? "-arm.elf" : "-riscv.elf") != nullptr;
    for (const char* mode : { "uncaught", "oom" })
      {
        const uint32_t g0 = g_guest_heap_grows, used0 = blk_used (pool ());
        int rc = app_rc_args (app, mode);
        std::snprintf (msg, sizeof msg,
                       "%s %s: the runtime ends the app (exit -1), not the system", app, mode);
        check (rc == -1, msg);
        if (guest && std::strcmp (mode, "oom") == 0)
          {
            /* Its heap grew from Core 0 until none was left, then new
             * ended it; the OS took the regions back with the process. */
            std::snprintf (msg, sizeof msg,
                           "%s oom: the guest heap grew (%lu regions from Core 0), "
                           "all back at its end",
                           app, static_cast<unsigned long> (g_guest_heap_grows - g0));
            check (g_guest_heap_grows - g0 >= 2u && blk_used (pool ()) == used0, msg);
          }
        rc = app_rc (other);
        std::snprintf (msg, sizeof msg, "%s after %s %s: runs in the slot (exit 0)", other, app, mode);
        check (rc == 0, msg);
        rc = app_rc (app);
        std::snprintf (msg, sizeof msg,
                       "%s after its %s end: throws and catches again (the old tables dropped)", app,
                       mode);
        check (rc == 0, msg);
      }
  };
  eh_hard_end ("eh-cppeh-ehx-riscv.elf", "sh-cppsh-riscv.elf");
  eh_hard_end ("eh-cppeh-ehx-arm.elf", "sh-cppsh-arm.elf");
#if ROOT_RV
  {
    /* Native RISC-V: every process's list of registered tables is empty
     * once it has ended, whatever the way. */
    unsigned left = 0u;
    for (unsigned i = 0u; i < kMaxProcSlots; ++i)
      if (!proc_at (i)->active)
        left += proc_at (i)->neh;
    check (left == 0u, "C++ hard end: no ended process has unwind tables still registered");
  }
#endif
  /* Shared libraries (docs/libraries.md, "Shared libraries"): two C++
   * apps share shp; shq imports from shp; cbk imports from the app (it is
   * linked with it, shc stays shared); newlib as libc-arm.lib. Each runs
   * twice: the second exec uses the copies in flash. */
  for (int run = 0; run < 2; ++run)
    {
      lib_test ("sa-arm.elf");
      lib_test ("sb-arm.elf");
      lib_test ("cb-arm.elf");
      lib_test ("cb-riscv.elf");
      lib_test ("shx-arm.elf");
      lib_test ("shx-riscv.elf");
      lib_test ("nl-arm.elf");
      lib_test ("sa-riscv.elf");
      lib_test ("sb-riscv.elf");
      lib_test ("nl-riscv.elf");
    }
  if (s_flash_ready && !s_cache_disabled && s_dir_copy >= 0)
    {
      /* One copy of shp per slot (and ISA), whatever the apps that use it. */
      unsigned per_slot[2][kMaxProcSlots] = {}, copies = 0u;
      pool_tmp<flash_obj_hdr> ht;
      for (unsigned i = 1u; ht.p != nullptr && i < kFlashDirEntries; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
          if (ent_valid (e) && e.kind == FK_LIBUNIT && e.reserved[0] >= 1u
              && e.reserved[0] <= kMaxProcSlots && obj_read (e, ht.p))
            {
              const int isa = strcasecmp (ht.p->libfiles[0].name, "shp-arm.lib") == 0     ? 0
                              : strcasecmp (ht.p->libfiles[0].name, "shp-riscv.lib") == 0 ? 1
                                                                                          : -1;
              if (isa >= 0)
                {
                  per_slot[isa][e.reserved[0] - 1u]++;
                  copies++;
                }
            }
        }
      bool one = true;
      for (unsigned k = 0u; k < kMaxProcSlots; ++k)
        one = one && per_slot[0][k] <= 1u && per_slot[1][k] <= 1u;
      if (copies != 0u)
        check (one, "shared libraries: shp-arm.lib and shp-riscv.lib have one copy per slot (sa and sb share it)");

      /* SMMU-aliased globally shared libraries (FK_LIBSHARE): shc has one
       * global fixed-VA entry per ISA (not one per slot), mapped from a
       * page-aligned data template in its flash extent. */
      unsigned nshc[2] = {}, shc_total = 0u;
      bool     share_layout = true, global_apps = true;
      bool     saw_share_app = false;
      for (unsigned i = 1u; ht.p != nullptr && i < kFlashDirEntries; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
          if (!ent_valid (e) || !obj_read (e, ht.p))
            continue;
          flash_obj_hdr& h = *ht.p;
          if (e.kind == FK_LIBSHARE)
            {
              shc_total++;
              const int isa = strcasecmp (h.libfiles[0].name, "shc-arm.lib") == 0     ? 0
                              : strcasecmp (h.libfiles[0].name, "shc-riscv.lib") == 0 ? 1
                                                                                      : -1;
              if (isa >= 0)
                nshc[isa]++;
              share_layout = share_layout && e.reserved[0] == 0u
                             && h.slot == 0u
                             && h.share_bytes != 0u
                             && (h.share_bytes & TLB_PAGE_MASK) == 0u
                             && h.share_va >= kShareVaBase
                             && h.share_va + h.share_bytes <= kShareVaEnd;
            }
          else if (e.kind == FK_APP)
            {
              const bool shc_only = (strcasecmp (h.name, "shx-arm.elf") == 0
                                     || strcasecmp (h.name, "shx-riscv.elf") == 0
                                     || strcasecmp (h.name, "cb-arm.elf") == 0
                                     || strcasecmp (h.name, "cb-riscv.elf") == 0);
              if (shc_only && h.has_lib_hdr)
                {
                  saw_share_app = true;
                  global_apps   = global_apps && h.slot == 0u;
                }
            }
        }
      if (shc_total != 0u)
        {
          bool one_shc = nshc[0] <= 1u && nshc[1] <= 1u;
          check (share_layout && one_shc,
                 "shared fixed-VA libraries: shc has one global entry per ISA, fixed VA in 0x6F000000-0x6FEFFFFF");
          check (!saw_share_app || global_apps,
                 "shared fixed-VA libraries: an app with only fixed-VA libraries has a global cache entry (slot 0)");
          /* Two address spaces map the same fixed VA from the same flash
           * template: writes are private, the template never changes. */
          flash_dir_ent se{};
          bool          found = false;
          for (unsigned i = 1u; ht.p != nullptr && i < kFlashDirEntries && !found; ++i)
            {
              flash_dir_ent e;
              std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
              if (ent_valid (e) && e.kind == FK_LIBSHARE && obj_read (e, ht.p))
                {
                  se    = e;
                  found = true;
                }
            }
          if (found)
            {
              const flash_obj_hdr& sh = *ht.p;
              tlb_space_t          sa, sb;
              const bool ok0 = tlb_space_init (&sa, "sharetest-a") == TLB_OK;
              const bool ok1 = tlb_space_init (&sb, "sharetest-b") == TLB_OK;
              const uintptr_t tpl
                  = static_cast<uintptr_t> (kAppStoreBase + se.extent + sh.data_off);
              const void* p1 = ok0 ? tlb_mmap_in (&sa, reinterpret_cast<void*> (static_cast<uintptr_t> (sh.share_va)),
                                                  sh.share_bytes, TLB_PROT_RW,
                                                  TLB_MAP_FIXED | TLB_MAP_PRIVATE | TLB_MAP_DIRECT
                                                      | TLB_MAP_LIB,
                                                  reinterpret_cast<const void*> (tpl), 0u)
                                   : TLB_MAP_FAILED;
              const void* p2 = ok1 ? tlb_mmap_in (&sb, reinterpret_cast<void*> (static_cast<uintptr_t> (sh.share_va)),
                                                  sh.share_bytes, TLB_PROT_RW,
                                                  TLB_MAP_FIXED | TLB_MAP_PRIVATE | TLB_MAP_DIRECT
                                                      | TLB_MAP_LIB,
                                                  reinterpret_cast<const void*> (tpl), 0u)
                                   : TLB_MAP_FAILED;
              uint32_t before = 0u, after = 0u, w1 = 0x11112222u, w2 = 0x33334444u;
              uint32_t r1 = 0u, r2 = 0u;
              std::memcpy (&before, reinterpret_cast<const void*> (tpl), 4u);
              bool ok = p1 != TLB_MAP_FAILED && p2 != TLB_MAP_FAILED
                        && tlb_write (&sa, sh.share_va, &w1, 4u) == TLB_OK
                        && tlb_write (&sb, sh.share_va, &w2, 4u) == TLB_OK
                        && tlb_read (&sa, sh.share_va, &r1, 4u) == TLB_OK
                        && tlb_read (&sb, sh.share_va, &r2, 4u) == TLB_OK;
              std::memcpy (&after, reinterpret_cast<const void*> (tpl), 4u);
              check (ok && r1 == w1 && r2 == w2 && before == after,
                     "shared fixed-VA data: two address spaces at the same VA have private pages; flash template unchanged");
              if (ok0)
                tlb_space_destroy (&sa);
              if (ok1)
                tlb_space_destroy (&sb);
            }
        }
    }
  /* Two different apps using the same globally shared fixed-VA library
   * (`shc`): `cb` uses per-app cbk + global shc, `shx` uses global shc.
   * Run both pairs concurrently: each process maps shc at the same fixed
   * VA in its own space and must see fresh private state. */
  if (need (4, "shared fixed-VA: two different apps share one unit",
            { "cb-arm.elf", "shx-arm.elf", "cb-riscv.elf", "shx-riscv.elf" }))
    {
      check (run_shell_cmd ("spawn cb-arm.elf shx-arm.elf") == 0
                 && run_shell_cmd ("wait") == 0,
             "shared fixed-VA: two different ARM apps run concurrently on the same global shc entry");
      check (run_shell_cmd ("spawn cb-riscv.elf shx-riscv.elf") == 0
                 && run_shell_cmd ("wait") == 0,
             "shared fixed-VA: two different RISC-V apps run concurrently on the same global shc entry");
    }
  /* .ELF apps of both ISAs from one source (OPER, tests/rp2350-unix-mixt):
   * on either root, one runs natively and the other as a guest on Core 1,
   * each placed and linked by scl::reloc (ARM and RISC-V relocations).
   * OPER returns -1 when one of its results is wrong, and wait then fails. */
  if (need (2, ".ELF apps of both ISAs (oper)", { "oper-arm.elf", "oper-riscv.elf" }))
    {
      check (run_shell_cmd ("spawn oper-arm.elf oper-riscv.elf") == 0,
             "cmd: spawn oper-arm.elf oper-riscv.elf (an ARM and a RISC-V .ELF app: native + guest)");
      check (run_shell_cmd ("wait") == 0,
             "oper-arm.elf + oper-riscv.elf: wait (both exit 0: their int and float results are right)");
    }
  if (need (4, "dual-core " N_SMP, { N_SMP }))
    {
      check (run_shell_cmd ("exec " N_SMP) == 0,
             "cmd: exec /" N_SMP " (background dual-core app, prompt returns!)");
      sysclock.sleep_for (350);
      check (run_shell_cmd ("ps") == 0, "cmd: ps (" N_SMP " running live)");
      {
        /* Its 2 threads sleep 20 ms per step and are woken by the clock CPU;
         * wake placement must still put them on both cores. */
        proc_slot_t* sp = proc_by_name (N_SMP);
        unsigned long n0 = sp ? sp->getcpu_n[0] : 0ul;
        unsigned long n1 = sp ? sp->getcpu_n[1] : 0ul;
        aprintf ("  sched: " N_SMP " getcpu() answered cpu=0 x%lu, cpu=1 x%lu\n",
                 n0, n1);
        check (n0 > 0ul && n1 > 0ul,
               "sched: " N_SMP " threads ran on CPU 0 and CPU 1 (wake placement)");
      }
      check (run_shell_cmd ("kill " N_SMP) == 0,
             "cmd: kill " N_SMP " (clean stop by app name)");
    }
  if (need (4, "SHM " N_PROD " + " N_CONS, { N_PROD, N_CONS }))
    {
      check (run_shell_cmd ("spawn " N_PROD " " N_CONS) == 0,
             "cmd: spawn " N_PROD " " N_CONS " (background POSIX SHM IPC)");
      sysclock.sleep_for (350);
      check (run_shell_cmd ("shm") == 0, "cmd: shm (ipc0 live @ 0x6FF00000, REFS=2)");
      check (run_shell_cmd ("kill " N_PROD " " N_CONS) == 0,
             "cmd: kill " N_PROD " " N_CONS " (multi-app kill!)");
      check (run_shell_cmd ("shm rm ipc0") == 0, "cmd: shm rm ipc0 (unlink & reclaim frames)");
      check (frames_check_report (aprintf),
             "frames after the SHM test: consistent, no stale eviction, none written while free");
    }
  if (need (3, "3-app spawn", { N_HELLO, N_VMEM, N_SMP }))
    {
      s_swap_apps_ran = true;
      check (run_shell_cmd ("spawn " N_HELLO " " N_VMEM " " N_SMP) == 0,
             "cmd: 3-app concurrent background SMP spawn (4 threads on 2 cores)");
      sysclock.sleep_for (350);
      check (run_shell_cmd ("ps") == 0, "cmd: ps (concurrent apps running live)");
      check (run_shell_cmd ("kill all") == 0,
             "cmd: kill all (stops & reaps all running apps)");
    }

  /* --- Heterogeneous tests: guest-ISA apps on Core 1, native apps unpinned --- */
  if (need (3, "hetero " G_HELLO, { G_HELLO }))
    {
      check (run_shell_cmd ("exec " G_HELLO) == 0,
             "hetero: exec " G_HELLO " (auto " NATIVE_ARCH "->" GUEST_ARCH " hot-switch + 4 MB VRAM)");
      check (run_shell_cmd ("wait") == 0,
             "hetero: wait (" G_HELLO " exits & auto-restores Core 1 -> " NATIVE_ARCH " SMP!)");
      check (run_shell_cmd ("cat " G_HELLO_LOG) == 0,
             "hetero: cat /" G_HELLO_LOG " (written on FAT32 by " GUEST_CPU "!)");
    }

  /* Cross-ISA POSIX SHM IPC: native producer -> 0x6FF00000 -> guest consumer. */
  if (need (5, "cross-ISA SHM", { N_PROD, G_CONS }))
    {
      check (run_shell_cmd ("spawn " N_PROD " " G_CONS) == 0,
             "hetero: spawn " NATIVE_ARCH " " N_PROD " + " GUEST_ARCH " " G_CONS " (cross-ISA SHM IPC)");
      sysclock.sleep_for (450);
      check (run_shell_cmd ("arch") == 0, "hetero: arch (Core 0=" NATIVE_ARCH ", Core 1=" GUEST_ARCH ")");
      check (run_shell_cmd ("shm") == 0, "hetero: shm (ipc0 shared " NATIVE_ARCH "<->" GUEST_ARCH ")");
      check (run_shell_cmd ("kill " N_PROD " " G_CONS) == 0,
             "hetero: kill " N_PROD " + " G_CONS " (auto-restores Core 1 -> " NATIVE_ARCH "!)");
      check (run_shell_cmd ("shm rm ipc0") == 0, "hetero: shm rm ipc0");
    }

  /* Reverse cross-ISA IPC: guest producer -> 0x6FF00000 -> native consumer. */
  if (need (3, "reverse cross-ISA SHM", { G_PROD, N_CONS, G_CASE }))
    {
      check (run_shell_cmd ("spawn " G_PROD " " N_CONS " " G_CASE) == 0,
             "hetero: spawn " G_PROD " + " N_CONS " + " G_CASE " (reverse cross-ISA IPC!)");
      sysclock.sleep_for (350);
      proc_inject_rx_str (G_CASE, "RiscV_250MHz!\r");
      sysclock.sleep_for (100);
      check (run_shell_cmd ("kill all") == 0,
             "hetero: kill " G_PROD " + " N_CONS " + " G_CASE);
      check (run_shell_cmd ("shm rm ipc0") == 0, "hetero: shm rm ipc0 (reverse IPC)");
    }

  /* 4-app mix: 2 native apps (Core 0) + 2 guest apps (Core 1). */
  if (need (6, "4-app mix", { N_PROD, G_CONS, N_CASE, G_VMEM }))
    {
      s_swap_apps_ran = true;
      check (run_shell_cmd ("spawn " N_PROD " " G_CONS " " N_CASE " " G_VMEM) == 0,
             "hetero: 4-app mixed spawn (2x " NATIVE_ARCH " on Core 0 + 2x " GUEST_ARCH " on Core 1!)");
      sysclock.sleep_for (500);
      proc_inject_rx_str (N_CASE, "Arm+RiscV!\r");
      sysclock.sleep_for (100);
      check (run_shell_cmd ("ps") == 0, "hetero: ps (2x " NATIVE_ARCH " + 2x " GUEST_ARCH " live!)");
      {
        /* µOS++ SMP style: Core 1 is offline (the guest ISA), yet no native
         * thread is pinned -- the shell and the native apps all keep AFF=0+1. */
        bool unpinned = (g_shell_thread->cpu_affinity () & 3u) == 3u
                        && (g_guest_proxy_thread->cpu_affinity () & 3u) == 3u;
        for (unsigned i = 0u; i < kMaxProcSlots; ++i)
          if (proc_at (i)->active && !proc_at (i)->is_guest)
            for (unsigned t = 0u; t < kMaxThreadsPerProc; ++t)
              if (proc_at (i)->th[t])
                unpinned = unpinned && (proc_at (i)->th[t]->cpu_affinity () & 3u) == 3u;
        check (g_core1_is_guest && !os::rtos::scheduler::cpu_online (1u) && unpinned,
               "hetero: Core 1 offline (" GUEST_CPU " guest), every " NATIVE_ARCH " thread unpinned (AFF=0+1)");
      }
      check (run_shell_cmd ("kill all") == 0,
             "hetero: kill all (cleanly stops 2x " NATIVE_ARCH " + 2x " GUEST_ARCH " & restores " NATIVE_ARCH " SMP!)");
      check (run_shell_cmd ("shm rm ipc0") == 0, "hetero: shm rm ipc0 after 4-app");
      check (run_shell_cmd ("arch") == 0, "hetero: arch (back to 2x " NATIVE_CPU " SMP!)");
    }

  /* Prove Core 1 is back as a native µOS++ SMP CPU. */
  if (need (2, "post-switchback " N_SMP, { N_SMP }))
    {
      check (run_shell_cmd ("exec " N_SMP) == 0,
             "hetero: post-switchback exec " N_SMP " (proves Core 1 back on " NATIVE_ARCH " SMP!)");
      sysclock.sleep_for (350);
      check (run_shell_cmd ("kill " N_SMP) == 0,
             "hetero: kill " N_SMP " after " NATIVE_ARCH " SMP switchback");
    }
  /* Step 2: many apps at once, half native and half guests (case waits
   * for keys until it is killed), each in its own block of the SRAM pool;
   * killed, they give every block back. With PSRAM a case app takes only
   * its globals (52 B) + heap + main stack: 8 take 164,352 B, so up to
   * max_procs 8 every slot is filled on the ARM root (260 KB pool) and on
   * a RISC-V root with the default 216 KB pool. Without PSRAM each block holds the app's code too
   * (about 25 KB each): 6 take 154,560 B, so at most 6 are spawned. */
  if (need (6, "max_procs apps at once", { N_CASE, G_CASE }))
    {
      /* With PSRAM a case app takes 20,544 B of the pool on average (8
       * take 164,352 B): as many as the pool holds, up to max_procs (a
       * RISC-V root with max_procs 8 needs a smaller pool, so 7 fit). */
      // A case app needs about 20.5 KB of pool blocks plus its ~0.9 KB
      // process descriptor; guests are capped by the mailbox tasks.
      constexpr unsigned kCaseFit = kPoolBytes / 22500u;
      const unsigned cap = kProcAdmitCap != 0u
                               ? (kProcAdmitCap < kMaxProcSlots ? kProcAdmitCap : kMaxProcSlots)
                               : kMaxProcSlots;
      const unsigned guestFit = 2u * static_cast<unsigned> (GUEST_MAX_TASKS);
      unsigned       n = app_area_ok () ? kCaseFit : 6u;
      if (n > cap)
        n = cap;
      if (n > guestFit)
        n = guestFit;
      if (n > kMaxProcSlots)
        n = kMaxProcSlots;
      char           cmd[200] = "spawn";
      for (unsigned i = 0u; i < n; ++i)
        {
          std::strcat (cmd, " ");
          std::strcat (cmd, (i < n / 2u) ? N_CASE : G_CASE);
        }
      aprintf ("  step 2: %u apps at once (%s)\n", n,
               app_area_ok () ? "PSRAM: max_procs, or what the pool holds" : "no PSRAM: at most 6 fit the pool");
      check (run_shell_cmd (cmd) == 0,
             "step 2: spawn apps (native + guests), each in a block of the SRAM pool");
      sysclock.sleep_for (300);
      unsigned running = 0u;
      for (unsigned i = 0u; i < kMaxProcSlots; ++i)
        running += (proc_at (i)->active && !proc_at (i)->done) ? 1u : 0u;
      check (run_shell_cmd ("ps") == 0 && running == n,
             "step 2: ps: all of them running at once");
      check (run_shell_cmd ("kill all") == 0, "step 2: kill all (every app reaped)");
      check (blk_used (pool ()) == 0u, "step 2: the SRAM pool is empty again (every block freed)");
      /* The case apps never end by themselves (always killed): they learn
       * from their killed runs, with the bigger margin, so their next run
       * gets less than the declared stack and at least 2 KB more than they
       * ever used. */
      for (int k = 0; k < 2; ++k)
        {
          const char* const a = k ? G_CASE : N_CASE;
          const bool        g = k != 0;
          s_memstat_mtx.lock ();
          const memstat_t* e  = memstat_find_l (a, g);
          const bool       ok = e != nullptr && e->learned && e->learn_stack >= e->stack_max + 2048u
                          && memstat_stack_for (e->learn_stack, g) < e->stack_sz;
          const uint32_t   nx = ok ? memstat_stack_for (e->learn_stack, g) : 0u;
          s_memstat_mtx.unlock ();
          char msg[160];
          std::snprintf (msg, sizeof msg,
                         "memstat: %s, only ever killed, learns from it: next stack %lu B, "
                         "below the declared one, 2 KB+ over its use",
                         a, static_cast<unsigned long> (nx));
          check (ok, msg);
        }
    }
  /* Placement by size (docs/dynamic_design.md 10.3), on the empty pool:
   * small blocks (as learned stacks and heaps are) pack at its top, so the
   * rest stays one free block from the bottom; the small ones that end
   * leave holes among the small ones only; and a big block still gets all
   * the free space below them. */
  if (blk_used (pool ()) != 0u)
    {
      s_skip += 3;
      aprintf ("  [SKIP] pool placement: the pool is not empty (3 checks)\n");
    }
  else
    {
      uint8_t* sm[12] = {};
      uint32_t sum    = 0u;
      bool     all    = true;
      for (unsigned i = 0u; i < 12u; ++i)
        {
          const uint32_t len = (i & 1u) ? 2304u : 1024u; /* a stack, a heap */
          sm[i]              = pool_take (len);
          all                = all && sm[i] != nullptr;
          sum += (len + kPoolAlign - 1u) & ~(kPoolAlign - 1u);
        }
      uint32_t       at0 = 1u, at1 = 1u;
      const uint32_t big0 = blk_largest (pool (), &at0);
      check (all && at0 == 0u && big0 == pool ().bytes - sum,
             "pool: small blocks pack at its top, the rest stays one free block from the bottom");
      for (unsigned i = 0u; i < 12u; i += 2u)
        {
          blk_free (pool (), sm[i]);
          sm[i] = nullptr;
        }
      const uint32_t big1 = blk_largest (pool (), &at1);
      check (at1 == 0u && big1 == big0,
             "pool: small blocks that end leave holes among the small ones, not in the big free block");
      uint8_t* const big = pool_take (2u * kSmallBlk);
      check (big == reinterpret_cast<uint8_t*> (pool ().base) && big1 >= kSmallBlk,
             "pool: a big block goes to the bottom of the free space, below the small ones");
      blk_free (pool (), big);
      for (uint8_t* b : sm)
        blk_free (pool (), b);
    }
  /* The SRAM arena (docs/dynamic_design.md 5.1), on the empty pool: the
   * TLB has every frame; a pool block borrows the frames under it and
   * gives them back when freed; the pool can take all but the TLB's
   * floor, not a page more; frames in use when the pool takes them have
   * their pages evicted, and these read back intact. */
  if (blk_used (pool ()) != 0u)
    {
      s_skip += 4;
      aprintf ("  [SKIP] SRAM arena: the pool is not empty (4 checks)\n");
    }
  else
    {
      tlb_stats_t st0, st1, st2;
      tlb_stats_get (&st0);
      check (st0.lent_frames == 0u && st0.free_frames <= kArenaFrames,
             "arena: an empty pool borrows nothing: the TLB has every frame of the arena");
      uint8_t* const b64 = pool_take (64u * 1024u); /* big: from the bottom, frame 0 */
      tlb_stats_get (&st1);
      blk_free (pool (), b64);
      tlb_stats_get (&st2);
      check (b64 == reinterpret_cast<uint8_t*> (pool ().base) && st1.lent_frames == 16u
                 && st2.lent_frames == 0u,
             "arena: a 64 KB pool block borrows the 16 frames under it; freed, they go back");
      /* Pages of the kernel's VRAM buffer, one word each, so that most
       * frames hold a page (dirty) when the pool takes them. */
      constexpr unsigned kPages = kArenaFrames - 4u;
      for (unsigned i = 0u; i < kPages; ++i)
        g_kbuf_vram[i * 1024u] = 0xA5000000u + i;
      uint8_t* const all  = blk_alloc (pool (), kPoolBytes);
      uint8_t* const more = all ? pool_take (4096u) : nullptr;
      tlb_stats_t    st3;
      tlb_stats_get (&st3);
      check (all != nullptr && more == nullptr && st3.lent_frames == kArenaFrames - kFloorFrames,
             "arena: the pool takes all but the TLB's floor (FRAMES_MIN_KB), not a page more");
      if (all != nullptr)
        std::memset (all, 0x5A, kPoolBytes); /* the borrowed frames are the pool's now */
      blk_free (pool (), more);
      blk_free (pool (), all);
      bool same = true;
      for (unsigned i = 0u; i < kPages; ++i)
        same = same && g_kbuf_vram[i * 1024u] == 0xA5000000u + i;
      tlb_stats_t st4;
      tlb_stats_get (&st4);
      /* Its pages go, so the frames are all free again (as vtest does). */
      tlb_madvise (g_kbuf_vram, kPages * 4096u, TLB_MADV_DONTNEED);
      check (same && st4.lent_frames == 0u && st4.evictions > st0.evictions,
             "arena: frames in use under a pool block: their pages evicted, and read back intact");
    }
  /* An address space's tables (docs/dynamic_design.md 5.5): none until it
   * maps something; its VMA table at its first mapping, its L1 table and
   * an L2 table at its first page; all back to the PSRAM table pool, and
   * its frame free, when it is destroyed. */
  {
    tlb_space_t sp;
    tlb_stats_t t0, t1, t2, t3, t4;
    tlb_stats_get (&t0);
    const bool ok0 = tlb_space_init (&sp, "tabletest") == TLB_OK;
    tlb_stats_get (&t1);
    check (ok0 && sp.l1t == nullptr && sp.vmas == nullptr && t1.l2_in_use == t0.l2_in_use,
           "tables: a new address space holds no PSRAM table (16 B of SRAM, not 2.3 KB)");
    void* const va = ok0 ? tlb_mmap_in (&sp, nullptr, 4096u, TLB_PROT_RW,
                                        TLB_MAP_ANON | TLB_MAP_PRIVATE, nullptr, 0u)
                         : TLB_MAP_FAILED;
    tlb_stats_get (&t2);
    const uint32_t vin = 0x7AB1E5u;
    uint32_t       vout = 0u;
    const bool     rw   = va != TLB_MAP_FAILED
                    && tlb_write (&sp, reinterpret_cast<uint32_t> (va), &vin, 4u) == TLB_OK
                    && tlb_read (&sp, reinterpret_cast<uint32_t> (va), &vout, 4u) == TLB_OK;
    tlb_stats_get (&t3);
    check (va != TLB_MAP_FAILED && sp.vmas != nullptr && t2.l2_in_use == t0.l2_in_use + 1u && rw
               && vout == vin && sp.l1t != nullptr && t3.l2_in_use == t0.l2_in_use + 3u,
           "tables: first mapping takes the VMA table; first page its L1 + an L2 table");
    if (ok0)
      tlb_space_destroy (&sp);
    tlb_stats_get (&t4);
    check (ok0 && sp.l1t == nullptr && sp.vmas == nullptr && t4.l2_in_use == t0.l2_in_use
               && t4.free_frames == t0.free_frames,
           "tables: destroyed, its 3 tables go back to the PSRAM pool and its frame is free");
  }
  /* The PSRAM fallback (ARM root): with only 4 KB of the pool free, a
   * process's 32 KB globals + heap block goes to the PSRAM heap area and
   * its stack still to the pool; freed, both areas are as before. */
  if (!psram_heap_ok () || blk_used (pool ()) != 0u)
    {
      s_skip += 2;
      aprintf ("  [SKIP] PSRAM fallback: %s (2 checks)\n",
               psram_heap_ok () ? "the pool is not empty" : "no PSRAM heap area on this root");
    }
  else
    {
      proc_slot_t  qslot{};
      proc_slot_t* q = &qslot;
      uint8_t* const hold = blk_alloc (pool (), kPoolBytes - 4096u);
      const bool     took = q && hold && proc_take_sram (q, 32768u, 2304u);
      const uintptr_t b   = took ? reinterpret_cast<uintptr_t> (q->blk) : 0u;
      const uintptr_t st  = took ? reinterpret_cast<uintptr_t> (q->stack_blk) : 0u;
      check (took && b >= kPsramHeapBase && b < kPsramHeapBase + kPsramHeapBytes
                 && st >= pool ().base && st < pool ().base + pool ().bytes,
             "PSRAM fallback: no pool gap for 32 KB: globals + heap in the PSRAM heap area, the stack in the pool");
      if (took)
        proc_free_sram (q);
      check (took && blk_used (s_pheap) == 0u && blk_used (pool ()) == kPoolBytes - 4096u,
             "PSRAM fallback: freed, the PSRAM heap area is empty and the pool as before");
      blk_free (pool (), hold);
    }
#if ELF_NATIVE_RT
  /* The growing heap, on a free process slot (no app needed): a 4 KB
   * first region, then 20,000 B (grows from the SRAM pool), then more than
   * the whole pool (grows into the PSRAM heap area); freed, every grown
   * region goes back. */
  {
    proc_slot_t  qslot{};
    proc_slot_t* q = &qslot;
    uint8_t* first = blk_alloc (pool (), 4096u);
    void*    a = nullptr;
    void*    b = nullptr;
    bool     in_pool = false, in_psram = false;
    if (first)
      {
        scheduler::kernel_critical_section scs;
        app_heap_init (q, first, first + 4096u);
        a       = app_heap_alloc (q, 20000u);
        in_pool = a != nullptr && q->nxheap == 1u && q->xheap[0].area == &pool ();
        if (psram_heap_ok ())
          {
            b        = app_heap_alloc (q, kPoolBytes);
            in_psram = b != nullptr && q->nxheap == 2u && q->xheap[1].area == &s_pheap;
          }
      }
    check (in_pool, "heap grows: 20,000 B beyond a 4 KB heap, from the SRAM pool");
    if (psram_heap_ok ())
      check (in_psram, "heap grows: more than the whole pool, from the PSRAM heap area");
    else
      {
        s_skip += 1;
        aprintf ("  [SKIP] heap grows into PSRAM: no PSRAM (1 check)\n");
      }
    bool back = false;
    if (first)
      {
        {
          scheduler::kernel_critical_section scs;
          app_heap_release (q, a);
          app_heap_release (q, b);
          back = q->nxheap == 0u && blk_used (s_pheap) == 0u;
          q->heap_lo = nullptr;
          q->heap_hi = nullptr;
        }
        blk_free (pool (), first);
      }
    check (back, "heap: the grown regions go back when free (pool and PSRAM)");
  }
  /* Global destructors (docs/dynamic_design.md 5.4): a list from the
   * process's heap, not a table of 16. 40 handlers on a free slot with a
   * 4 KB heap: all registered, all run, last registered first. */
  {
    proc_slot_t  qslot{};
    proc_slot_t* q = &qslot;
    uint8_t* const first = blk_alloc (pool (), 4096u);
    static unsigned s_atx_n, s_atx_bad;
    s_atx_n = s_atx_bad = 0u;
    constexpr unsigned kN = 40u;
    unsigned           added = 0u;
    uint32_t           used  = 0u;
    if (first)
      {
        {
          scheduler::kernel_critical_section scs;
          app_heap_init (q, first, first + 4096u);
        }
        q->heap_used  = 0u; /* a free slot: exec sets them again */
        q->heap_peak  = 0u;
        q->atx        = nullptr;
        q->fini_base  = 0u;
        q->fini_count = 0u;
        for (unsigned i = 0u; i < kN; ++i)
          added += app_atexit_push (
                       q,
                       [] (void* a) {
                         /* last registered first: kN-1, kN-2, ... 0 */
                         if (reinterpret_cast<uintptr_t> (a) != kN - 1u - s_atx_n)
                           s_atx_bad++;
                         s_atx_n++;
                       },
                       reinterpret_cast<void*> (static_cast<uintptr_t> (i)))
                           == 0
                       ? 1u
                       : 0u;
        used = q->heap_used;
      }
    check (added == kN && used >= kN * sizeof (proc_slot_t::atx_node),
           "atexit: 40 handlers (a fixed table held 16), their nodes in the process's heap");
    if (first)
      elf_run_fini (q);
    check (first != nullptr && s_atx_n == kN && s_atx_bad == 0u && q->atx == nullptr,
           "atexit: all 40 run, last registered first; the list is empty after");
    if (first)
      {
        {
          scheduler::kernel_critical_section scs;
          q->heap_lo = nullptr;
          q->heap_hi = nullptr;
        }
        blk_free (pool (), first);
      }
  }
#endif
  /* Dynamic library-window pool (code-vmem-smmu.md 3.1.3.1): one window
   * per process that needs libraries, bounded by lib_area_kb / lib_window_kb,
   * independent of process-slot number; all free when released. */
  {
    int      ids[kLibWindows];
    bool     ok = true;
    unsigned n  = 0u;
    for (unsigned i = 0u; i < kLibWindows; ++i)
      {
        ids[i] = lib_window_alloc ();
        if (ids[i] < 0)
          ok = false;
        else
          n++;
      }
    check (ok && n == kLibWindows && lib_window_alloc () < 0,
           "windows: lib_area_kb / lib_window_kb windows allocate independently; next fails cleanly");
    for (unsigned i = 0u; i < n; ++i)
      lib_window_release (ids[i]);
    check (lib_window_alloc () == 0,
           "windows: released windows return to the pool for the next process");
    lib_window_release (0);
  }
  if (need (1, "8+ hot-switches", { G_HELLO, N_PROD, G_CONS, G_PROD, N_CONS, G_CASE, N_CASE, G_VMEM }))
    {
      check (g_guest_switches >= 8u && !g_core1_is_guest,
             "hetero: 8+ live " NATIVE_ARCH "<->" GUEST_ARCH " hot-switches completed cleanly");
    }
  check (os::rtos::scheduler::cpu_online (1u)
             && (g_shell_thread->cpu_affinity () & 3u) == 3u,
         "hetero: Core 1 back online in µOS++ SMP, shell AFF=0+1");

  check (run_shell_cmd ("vtest") == 0,
         "cmd: vtest (16 MiB C++ new[]/delete[] + 16 MiB .vram_bss)");
#if CODE_ARENA_PAGES > 0
  check (cmd_codetest () == 0, "code-VMEM: codetest native page-in probe");
  {
    const char* np  = ROOT_RV ? "paged-riscv.elf" : "paged-arm.elf";
    const char* npm = ROOT_RV ? "paged-main-riscv.elf" : "paged-main-arm.elf";
    const char* xp  = ROOT_RV ? "paged-arm.elf" : "paged-riscv.elf";
    const char* xpm = ROOT_RV ? "paged-main-arm.elf" : "paged-main-riscv.elf";
    if (seed_has (np))
      {
        check (app_rc (np) == 0, "code-VMEM: native paged fixture runs (trap-stub page-in)");
        check (app_rc (np) == 0, "code-VMEM: native paged fixture runs again from its cached Flash entry");
        code_vmem_stats_t cs;
        code_vmem_stats_get (&s_code_vm, &cs);
        check (cs.free_pages == cs.total_pages && cs.resident_pages == 0u
                   && cs.stubbed_pages == 0u,
               "code-VMEM: arena span freed back to stubs after exit");
      }
    if (seed_has (npm))
      check (app_rc (npm) == 0,
             "code-VMEM: native normal-libunix paged fixture runs (main/printf/crt0)");
    if (seed_has (xp) && (ROOT_RV || 1))
      check (app_rc (xp) == 0,
             "code-VMEM: guest paged fixture runs through supervisor code-fault RPC");
    if (seed_has (xpm))
      check (app_rc (xpm) == 0,
             "code-VMEM: guest normal-libunix paged fixture runs");
    {
      const char* on  = ROOT_RV ? "paged-overlay-riscv.elf" : "paged-overlay-arm.elf";
      const char* oa  = ROOT_RV ? "paged-ovl-a-riscv.elf" : "paged-ovl-a-arm.elf";
      const char* ob  = ROOT_RV ? "paged-ovl-b-riscv.elf" : "paged-ovl-b-arm.elf";
      const char* ox  = ROOT_RV ? "paged-overlay-arm.elf" : "paged-overlay-riscv.elf";
      const char* oxa = ROOT_RV ? "paged-ovl-a-arm.elf" : "paged-ovl-a-riscv.elf";
      const char* oxb = ROOT_RV ? "paged-ovl-b-arm.elf" : "paged-ovl-b-riscv.elf";
      if (seed_has (on) && seed_has (oa) && seed_has (ob))
        {
          check (app_rc (on) == 0,
                 "code-VMEM: overlay app loads/switches A,B,A");
          check (app_rc (on) == 0,
                 "code-VMEM: overlay app reuses cached overlay images");
          code_vmem_stats_t oc;
          code_vmem_stats_get (&s_code_vm, &oc);
          check (oc.free_pages == oc.total_pages && oc.resident_pages == 0u
                     && oc.stubbed_pages == 0u,
                 "code-VMEM: overlay window and base span freed after exit");
        }
      if (seed_has (ox) && seed_has (oxa) && seed_has (oxb))
        check (app_rc (ox) == 0,
               "code-VMEM: guest overlay app loads guest overlays via RPC");
    }
    auto paged_entries = [] (const char* name) -> unsigned {
      unsigned n = 0u;
      pool_tmp<flash_obj_hdr> ht;
      if (s_dir_copy < 0 || ht.p == nullptr)
        return 0u;
      for (unsigned i = 1u; i < kFlashDirEntries; ++i)
        {
          flash_dir_ent e;
          std::memcpy (&e, dir_ent_at (s_dir_copy, i), sizeof (e));
          if (ent_valid (e) && e.kind == FK_APP && obj_read (e, ht.p)
              && ht.p->paged != 0u && strcasecmp (ht.p->name, name) == 0)
            n++;
        }
      return n;
    };
    if (seed_has (npm))
      {
        /* Cached Flash entry reuse: a second run does not create a new copy. */
        const unsigned pe0 = paged_entries (npm);
        check (app_rc (npm) == 0 && pe0 >= 1u && paged_entries (npm) == pe0,
               "code-VMEM: normal paged fixture reuses its persistent Flash entry");
        /* LRU eviction/refill under a small resident limit. */
        code_vmem_stats_t c0, c1;
        code_vmem_stats_get (&s_code_vm, &c0);
        check (run_shell_cmd ("code limit 4") == 0,
               "code-VMEM: code limit 4 (LRU eviction on)");
        const int erc = app_rc (npm);
        code_vmem_stats_get (&s_code_vm, &c1);
        check (run_shell_cmd ("code limit 0") == 0,
               "code-VMEM: code limit 0 (LRU eviction off)");
        check (erc == 0 && c1.evictions > c0.evictions
                   && c1.free_pages == c1.total_pages && c1.resident_pages == 0u
                   && c1.stubbed_pages == 0u,
               "code-VMEM: LRU eviction, refill and full arena cleanup on exit");
        /* Kill a running paged app: span/backing/descriptor all freed. */
        char cmd[80];
        std::snprintf (cmd, sizeof cmd, "exec %s wait", npm);
        const uint32_t p0 = blk_used (pool ());
        const bool started = run_shell_cmd (cmd) == 0;
        sysclock.sleep_for (80);
        uint32_t wait_pid = 0u;
        for (unsigned i = 0u; i < kMaxProcSlots; ++i)
          if (proc_at (i)->active && proc_at (i)->code_paged
              && std::strcmp (proc_at (i)->name, npm) == 0)
            wait_pid = proc_at (i)->pid;
        std::snprintf (cmd, sizeof cmd, "code evict %lu 0",
                       static_cast<unsigned long> (wait_pid));
        const bool evicted = wait_pid != 0u && run_shell_cmd (cmd) == 0;
        std::snprintf (cmd, sizeof cmd, "kill %s", npm);
        const bool killed = run_shell_cmd (cmd) == 0;
        code_vmem_stats_get (&s_code_vm, &c1);
        check (started && evicted && killed && c1.free_pages == c1.total_pages
                   && c1.stubbed_pages == 0u && blk_used (pool ()) == p0,
               "code-VMEM: explicit page eviction and killing a paged app free span/backend/descriptor");
        /* Arena full: more concurrent long-running paged apps than the arena
         * can hold: the extra one is rejected at admission; all partial
         * allocations are released after the running ones are killed. */
        unsigned started_n = 0u;
        bool     last_ok   = true;
        for (unsigned i = 0u; i < 8u; ++i)
          {
            std::snprintf (cmd, sizeof cmd, "exec %s wait", npm);
            last_ok = run_shell_cmd (cmd) == 0;
            if (!last_ok)
              break;
            started_n++;
          }
        sysclock.sleep_for (20);
        check (!last_ok && started_n >= 1u && started_n < 8u,
               "code-VMEM: arena-full admission rejects extra paged app");
        (void)run_shell_cmd ("kill all");
        code_vmem_stats_get (&s_code_vm, &c1);
        check (c1.free_pages == c1.total_pages && c1.resident_pages == 0u
                   && c1.stubbed_pages == 0u && blk_used (pool ()) == p0,
               "code-VMEM: after arena-full failure and kill all, arena and pool are clean");
      }
    if (seed_has (np) && seed_has (xp))
      {
        code_vmem_stats_t cc;
        const uint32_t    p0 = blk_used (pool ());
        char              cmd[96];
        std::snprintf (cmd, sizeof cmd, "spawn %s %s", np, xp);
        const bool launched = run_shell_cmd (cmd) == 0;
        const bool waited = run_shell_cmd ("wait") == 0;
        code_vmem_stats_get (&s_code_vm, &cc);
        check (launched && waited && cc.free_pages == cc.total_pages
                   && cc.stubbed_pages == 0u && blk_used (pool ()) == p0,
               "code-VMEM: concurrent native+guest paged apps run and free their spans");
      }
    check (flash_check (true) == 0,
           "code-VMEM: persistent page CRC manifests verify (flash check)");
  }
#endif
  check (run_shell_cmd ("free") == 0, "cmd: free");

  tlb_stats_t    st;
  tlb_sd_stats_t sds;
  tlb_stats_get (&st);
  tlb_sd_stats_get (&sds);
  check (sds.errors == 0u, "zero microSD I/O errors across FAT32 + swap");
  check (st.lent_frames == 0u && st.free_frames == kArenaFrames,
         "zero leaked SRAM frames (and none still lent to the pool)");
  check (blk_used (pool ()) == 0u, "zero leaked SRAM pool blocks (step 2)");
  check (frames_check_report (aprintf),
         "frames at the end: consistent, no stale eviction, none written while free");
  /* Only the VMEM apps make the swap work (in the 3-app spawn and 4-app
   * mix groups); without them there is nothing to check. */
  if (s_swap_apps_ran)
    check (st.swap_outs > 0u && st.swap_ins > 0u,
           "live dual-core microSD swap exercised alongside FAT32");
  else
    {
      s_skip++;
      aprintf ("  [SKIP] microSD swap: no VMEM app ran (3-app spawn / 4-app mix) (1 check)\n");
    }

  aprintf ("\n");
  memstat_print ();
  {
    /* The µOS++ heap (the RAM after the image): its peak use since boot,
     * the number the link's floor stands for (unix_rv.ld: 43 KB). */
    extern char _Heap_Begin, _Heap_Limit;
    os::rtos::memory::memory_resource* r = os::rtos::memory::get_default_resource ();
#if ELF_NATIVE_RT
    r = s_app_uos_res.os_res; /* the default is the apps' wrapper (uos_api_init) */
#endif
    aprintf ("\nOS heap: peak %lu of %lu B used (now %lu)\n",
             static_cast<unsigned long> (r->max_allocated_bytes ()),
             static_cast<unsigned long> (&_Heap_Limit - &_Heap_Begin),
             static_cast<unsigned long> (r->allocated_bytes ()));
  }
  aprintf ("Totals: checks %d pass / %d fail / %d skipped | SD %lu rd / %lu wr (%lu err) | frames %lu/%lu free\n",
           s_pass, s_fail, s_skip, static_cast<unsigned long> (sds.read_pages),
           static_cast<unsigned long> (sds.write_pages),
           static_cast<unsigned long> (sds.errors),
           static_cast<unsigned long> (st.free_frames),
           static_cast<unsigned long> (kArenaFrames));
  aprintf ("RESULT: %s\n", (s_fail == 0) ? "PASS" : "FAIL");

#if INTERACTIVE_SHELL
  interactive_uart_loop ();
#else
  app_exit (s_fail == 0 ? 0 : 1);
#endif
  return 0;
}
