/*
 * smmu.h - a software MMU for the Arm Cortex-M33 (ARMv8-M Mainline).
 *
 * The Cortex-M33 has a PMSAv8 MPU, which protects but never translates. This
 * library adds demand-paged virtual memory on top of it:
 *
 *  - a virtual window (by default 0x60000000..0x60FFFFFF) is covered by two
 *    overlapping MPU regions; ARMv8-M faults every access that matches more
 *    than one region (rule RLLLP), privileged or not, so every load and store
 *    to the window raises a precise MemManage fault (or a HardFault, when the
 *    MemManage fault cannot be taken at the current priority);
 *  - the fault handler decodes the faulting Thumb-2 instruction, translates
 *    each address through the page table of the current address space,
 *    brings the page in if needed (zero fill, copy from a source, or a read
 *    from a backing store), performs the access on the physical frame,
 *    writes the destination registers, and resumes after the instruction.
 *
 * Every access to the window is emulated (about 2 us at 150 MHz on the
 * RP2350, measured); smmu_pin() gives a direct pointer for hot loops.
 *
 * The page tables are only touched under one lock, and no translation is
 * cached anywhere else, so SMP needs no TLB shootdown. See
 * docs/SOFTWARE-MMU.md.
 */

#ifndef SMMU_SMMU_H_
#define SMMU_SMMU_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* -------------------------------------------------------------------------
 * Limits (override on the command line).
 */

#ifndef SMMU_MAX_CPUS
#define SMMU_MAX_CPUS 2
#endif

#ifndef SMMU_MAX_MAPS
#define SMMU_MAX_MAPS 8 /* mappings per address space */
#endif

/* -------------------------------------------------------------------------
 * Results.
 */

typedef enum
{
  SMMU_OK = 0,
  SMMU_E_INVAL = -1,  /* bad argument (alignment, range) */
  SMMU_E_NOMEM = -2,  /* no free mapping slot, swap slot, or frame */
  SMMU_E_EXIST = -3,  /* overlaps an existing mapping */
  SMMU_E_FAULT = -4,  /* address not mapped */
  SMMU_E_ACCESS = -5, /* protection violation */
  SMMU_E_IO = -6,     /* the backing store failed */
  SMMU_E_BUSY = -7,   /* a page in the range is pinned */
} smmu_result_t;

/* -------------------------------------------------------------------------
 * Backing stores. Offsets and lengths are in bytes and page aligned.
 */

enum
{
  /* Plain memory the CPU addresses directly (memcpy is enough). */
  SMMU_BE_MEMORY = 1u << 0,
  /* Wears out when written (flash): never accepted as swap. */
  SMMU_BE_WEAR_LIMITED = 1u << 1,
  /* May take milliseconds (SD card): needs the pager thread, which is not
   * implemented yet, so it is refused for now. */
  SMMU_BE_SLOW = 1u << 2,
  /* Read twice and compare, retrying on a mismatch (marginal XIP flash). */
  SMMU_BE_VERIFY = 1u << 3,
  /* Read-only. */
  SMMU_BE_READONLY = 1u << 4,
};

typedef struct smmu_backend
{
  int (*read) (const struct smmu_backend* be, uint32_t offset, void* dst,
               uint32_t len);
  int (*write) (const struct smmu_backend* be, uint32_t offset,
                const void* src, uint32_t len);
  void* ctx;
  uint32_t size;  /* bytes */
  uint32_t flags; /* SMMU_BE_* */
} smmu_backend_t;

/* A backend over memory the CPU can address directly: internal SRAM, or a
 * memory-mapped external RAM. On the RP2350 pass the uncached alias of the
 * PSRAM (0x15000000): writing pages through the cached alias is three times
 * slower (measured). */
void smmu_backend_memory_init (smmu_backend_t* be, void* base, uint32_t size,
                               uint32_t flags);

/* -------------------------------------------------------------------------
 * Global configuration.
 */

typedef struct smmu_frame
{
  struct smmu_space* owner; /* NULL when free */
  uint32_t vpn;
  uint16_t pin; /* pin count; pinned frames are never evicted */
  uint16_t pad;
} smmu_frame_t;

/* Maximum number of swap slots (262,144 x 4 KB = 1 GB). */
#define SMMU_MAX_SWAP_SLOTS (1u << 18)

/* Page table entry (8 bytes). */
typedef struct smmu_pte
{
  uint16_t frame; /* valid when SMMU_PTE_PRESENT */
  uint8_t flags;
  uint8_t pad;
  uint32_t slot; /* swap slot + 1; 0 = none (up to SMMU_MAX_SWAP_SLOTS) */
} smmu_pte_t;

enum
{
  SMMU_PTE_PRESENT = 1u << 0,
  SMMU_PTE_ACCESSED = 1u << 1,
  SMMU_PTE_DIRTY = 1u << 2,
};

typedef struct smmu_config
{
  uint32_t window_base; /* page aligned */
  uint32_t window_size; /* bytes, multiple of the page size */
  uint32_t page_shift;  /* 8..16; 10 = 1 KB, 12 = 4 KB */

  void* frame_memory;       /* nframes << page_shift bytes, 8-aligned */
  smmu_frame_t* frame_desc; /* nframes descriptors */
  uint32_t nframes;         /* at most 65535 */

  const smmu_backend_t* swap; /* NULL: dirty anonymous pages stay resident */
  uint32_t* swap_bitmap;      /* (swap->size >> page_shift) bits, at most
                                 SMMU_MAX_SWAP_SLOTS (1 GB at 4 KB pages) */

  smmu_pte_t* global_pte; /* page table of the global space */

  uint32_t mpu_region; /* first of the two MPU regions used for the trap */
} smmu_config_t;

/* -------------------------------------------------------------------------
 * Address spaces and mappings.
 */

enum
{
  SMMU_PROT_NONE = 0,
  SMMU_PROT_READ = 1u << 0,
  SMMU_PROT_WRITE = 1u << 1,
  SMMU_PROT_RW = SMMU_PROT_READ | SMMU_PROT_WRITE,
};

typedef enum
{
  /* Zero-filled on first touch; dirty pages go to swap. */
  SMMU_MAP_ANON = 0,
  /* Private copy of a source (const data in flash, or a read-only backend):
   * pages are copied in on first touch; written pages become private and go
   * to swap (copy on write); clean pages are dropped on eviction. The source
   * is never written. */
  SMMU_MAP_COPY = 1,
  /* Shared view of a backend: pages are read from it, and dirty pages are
   * written back on eviction and by smmu_sync(). */
  SMMU_MAP_BACKEND = 2,
} smmu_map_kind_t;

typedef struct smmu_map
{
  uint32_t start, end; /* virtual, page aligned; end exclusive; 0/0 = free */
  uint8_t prot;
  uint8_t kind;
  uint8_t pad[2];
  const void* src;               /* SMMU_MAP_COPY from memory */
  const smmu_backend_t* backend; /* SMMU_MAP_COPY from a backend, BACKEND */
  uint32_t offset;               /* offset in src or backend */
} smmu_map_t;

typedef struct smmu_space
{
  smmu_pte_t* pte; /* one per page of the window */
  smmu_map_t map[SMMU_MAX_MAPS];
  const char* name;
} smmu_space_t;

/* Entries a page table needs (window_size >> page_shift). */
uint32_t smmu_space_entries (void);

/* The page size in bytes. */
uint32_t smmu_page_size (void);

/* -------------------------------------------------------------------------
 * Statistics.
 */

typedef struct smmu_stats
{
  uint32_t faults;    /* trapped instructions */
  uint32_t escalated; /* of which arrived as HardFault */
  uint32_t reads, writes;
  uint32_t page_ins; /* major faults */
  uint32_t zero_fills, copy_ins, swap_ins, backend_ins;
  uint32_t evictions, swap_outs, backend_outs;
  uint32_t segv;
  uint32_t excl_ok, excl_fail;
  uint32_t fp;
  uint32_t verify_retries;
} smmu_stats_t;

/* -------------------------------------------------------------------------
 * Faults the emulator cannot resolve.
 */

typedef enum
{
  SMMU_FAULT_UNMAPPED = 1,
  SMMU_FAULT_PROT = 2,
  SMMU_FAULT_IO = 3,
  SMMU_FAULT_UNSUPPORTED = 4, /* instruction not decoded */
  SMMU_FAULT_NOMEM = 5,       /* no frame could be freed */
} smmu_fault_reason_t;

typedef struct smmu_fault_info
{
  uint32_t va;
  uint32_t pc;
  uint16_t insn[2];
  uint8_t write;
  uint8_t reason;
  uint8_t cpu;
} smmu_fault_info_t;

typedef enum
{
  /* Panic: the default; calls smmu_port_panic(). */
  SMMU_SEGV_PANIC = 0,
  /* Skip the access: loads read zero, stores are dropped, and execution
   * continues. */
  SMMU_SEGV_SKIP = 1,
} smmu_segv_action_t;

/* Weak; override to handle a protection or mapping fault. Runs in the fault
 * handler with the smmu lock held: it must not access the window nor call
 * the smmu API. */
smmu_segv_action_t smmu_segv_hook (const smmu_fault_info_t* info);

/* The last unresolved fault, for a debugger or a panic report. */
extern smmu_fault_info_t smmu_last_fault;

/* -------------------------------------------------------------------------
 * API. Safe to call from any core and from interrupts (it takes the lock
 * with interrupts masked). Never pass a pointer into the window as a
 * kernel-side buffer.
 */

int smmu_init (const smmu_config_t* cfg);

/* Program the two trap regions in this core's MPU, enable the MPU
 * (PRIVDEFENA = 1, other regions untouched) and the MemManage fault at
 * priority 0. Call on every core. */
int smmu_mpu_install (void);

smmu_space_t* smmu_global_space (void);

int smmu_space_init (smmu_space_t* sp, smmu_pte_t* pte, const char* name);
void smmu_space_destroy (smmu_space_t* sp);

/* Make a space current on this core (bare metal). Under an RTOS the port
 * hook smmu_port_current_space() normally decides instead. NULL = only the
 * global space. */
void smmu_activate (smmu_space_t* sp);

/* COPY: give src (memory) or backend (read through it). BACKEND: give
 * backend. ANON: neither. */
int smmu_map (smmu_space_t* sp, uint32_t va, uint32_t len, unsigned prot,
              smmu_map_kind_t kind, const void* src,
              const smmu_backend_t* backend, uint32_t offset);
int smmu_unmap (smmu_space_t* sp, uint32_t va, uint32_t len);
int smmu_protect (smmu_space_t* sp, uint32_t va, uint32_t len,
                  unsigned prot);

/* Write the dirty pages of SMMU_MAP_BACKEND mappings back. */
int smmu_sync (smmu_space_t* sp, uint32_t va, uint32_t len);

/* Kernel-side access without faults (sp NULL = the current space). */
int smmu_read (smmu_space_t* sp, uint32_t va, void* dst, uint32_t len);
int smmu_write (smmu_space_t* sp, uint32_t va, const void* src,
                uint32_t len);

/* Bring the page holding va in, pin it, and return the physical address that
 * backs va. Valid until smmu_unpin(). With write set, the page is marked
 * dirty (the caller may write through the pointer). NULL on error. */
void* smmu_pin (smmu_space_t* sp, uint32_t va, int write);
void smmu_unpin (smmu_space_t* sp, uint32_t va);

/* Cancel this core's emulated exclusive reservation. A native CLREX does
 * not reach the emulated monitor: call this from the context switch. */
void smmu_clrex (void);

void smmu_get_stats (smmu_stats_t* out);
void smmu_reset_stats (void);
uint32_t smmu_free_frames (void);
uint32_t smmu_free_slots (void);

/* -------------------------------------------------------------------------
 * Low-level entry, used by the assembly fault stubs (smmu-fault-m33.S). The
 * layout matches the order the stub pushes.
 */

typedef struct smmu_exc
{
#if defined(__ARM_FP)
  uint32_t s[32]; /* live s0-s31 at entry; written back at exit */
#endif
  uint32_t r4_r11[8];
  uint32_t msp;  /* MSP at exception entry */
  uint32_t psp;  /* PSP at exception entry */
  uint32_t kind; /* 0 = MemManage, 1 = HardFault */
  uint32_t exc_return;
} smmu_exc_t;

/* Returns 0 when the fault was resolved, non-zero when it was not ours. */
int smmu_fault_dispatch (smmu_exc_t* x);

#ifdef __cplusplus
}
#endif

#endif /* SMMU_SMMU_H_ */
