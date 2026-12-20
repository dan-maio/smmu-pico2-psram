/*
 * code_vmem.h - executable code arena / demand-paging core.
 *
 * The RP2350 has no hardware MMU; instruction fetch addresses are physical.
 * This module implements the portable part of the Level-1 code-VMEM design:
 * a fixed physical executable arena, per-app contiguous page spans allocated
 * dynamically by the OS, repeat-trap pages when a page is not resident, and
 * a page-in state machine that returns to the same PC after installing code.
 *
 * The module owns no memory and no locks:
 *   - the caller supplies the arena address, page descriptors and a 4 KB
 *     staging buffer;
 *   - the caller serialises faults/alloc/free with its code-manager lock;
 *   - the callbacks perform backing-store I/O (read_page) and the physical
 *     install step: copy staging -> cached executable memory, clean and
 *     invalidate the XIP/cache lines for that range, and execute barriers
 *     (install_page).  verify_page is optional (e.g. read-back/CRC check).
 *
 * This matches the upstream psram-exec recipe (SRAM staging -> cached PSRAM
 * -> XIP cache clean + invalidate -> dsb/isb or fence.i).  On the no-PSRAM
 * Pico 2/WeAct port the executable arena is carved from SRAM, so install_page
 * only copies and synchronises instruction fetch. The actual cache/maintenance
 * lives in the port/OS callbacks so this core is host-testable.
 */
#ifndef TLB_SMMU_CODE_VMEM_H
#define TLB_SMMU_CODE_VMEM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define CODE_VMEM_PAGE_SIZE 4096u
#define CODE_VMEM_MAGIC     0x43564D4Du /* 'CVMM' */

#define CODE_VMEM_ISA_ARM   1u
#define CODE_VMEM_ISA_RISCV 2u

/* Page flag bit: fixed/resident metadata page that must never be evicted
 * (for example a .rodata page whose reads do not go through the instruction
 * fault hook). */
#define CODE_PAGE_FLAG_PINNED 0x01u

/* Return codes. */
#define CODE_VMEM_OK        0
#define CODE_VMEM_E_INVAL   (-1)
#define CODE_VMEM_E_NOSPACE (-2)
#define CODE_VMEM_E_EXISTS  (-3)
#define CODE_VMEM_E_NOTFOUND (-4)
#define CODE_VMEM_E_IO      (-5)
#define CODE_VMEM_E_VERIFY  (-6)
#define CODE_VMEM_E_BUSY    (-7)

typedef enum
{
  CODE_PAGE_FREE = 0,    /* unassigned, no live app owns this page */
  CODE_PAGE_STUBBED,     /* filled with repeated trap opcodes; backing valid */
  CODE_PAGE_LOADING,     /* a core is installing the page */
  CODE_PAGE_RESIDENT,    /* real code bytes installed */
  CODE_PAGE_FAULTED      /* backing/install/verify failed */
} code_page_state_t;

/* Result of code_vmem_fault(pc). */
typedef enum
{
  CODE_FAULT_NOT_ARENA = 0, /* PC is outside the code arena */
  CODE_FAULT_NOT_OWNED,     /* arena page is FREE */
  CODE_FAULT_REAL,          /* page is RESIDENT: real UDF/illegal instruction */
  CODE_FAULT_LOADED,        /* page installed; retry the same PC */
  CODE_FAULT_FAULTED,       /* page is FAULTED or loading it failed */
  CODE_FAULT_BUSY,          /* another core is already loading this page */
  CODE_FAULT_INVAL          /* invalid arguments/state */
} code_fault_result_t;

/* One 12-byte descriptor per arena page (keep <= 16 bytes: metadata is
 * 16 bytes/page when reserved in PSRAM, or a static descriptor array in the
 * no-PSRAM SRAM-arena port). */
typedef struct
{
  uint32_t backing_ref; /* opaque page reference passed to read_page() */
  uint16_t owner;       /* live app/code-space ID; 0 = free */
  uint16_t span_page;   /* page index inside that app's code span */
  uint8_t  state;       /* code_page_state_t */
  uint8_t  flags;       /* CODE_PAGE_FLAG_* */
  uint16_t last_used;   /* LRU generation within this arena */
  uint8_t  isa;         /* CODE_VMEM_ISA_* of the code that owns this page */
  uint8_t  reserved;    /* keep 16-byte descriptor stride */
} code_page_t;

/* Callbacks supplied by the port/OS. */
typedef struct
{
  /* Fill dst with the 4 KB backing page for backing_ref. 0 = success. */
  int (*read_page) (void *ctx, uint32_t backing_ref, void *dst);
  /* Copy src -> the executable address dst_addr, perform cache maintenance
   * (clean+invalidate, barriers) and return 0 on success. */
  int (*install_page) (void *ctx, uintptr_t dst_addr, const void *src,
                       uint32_t len);
  /* Optional: verify the installed page (read-back/CRC). NULL = skip. */
  int (*verify_page) (void *ctx, uintptr_t dst_addr, const void *src,
                      uint32_t len);
  /* Optional: return non-zero when evicting this resident page of owner is
   * safe (single-core execution, RX page, not currently executing).
   * NULL = allow the core's conservative default (skip PINNED pages). */
  int (*can_evict) (void *ctx, uint16_t owner, uint32_t span_page);
} code_vmem_ops_t;

typedef struct
{
  uint32_t total_pages;
  uint32_t free_pages;
  uint32_t stubbed_pages;
  uint32_t loading_pages;
  uint32_t resident_pages;
  uint32_t faulted_pages;
  uint32_t alloc_spans;
  uint32_t free_spans;
  uint32_t faults;        /* page-miss traps handled for STUBBED pages */
  uint32_t loads;         /* successful page-ins */
  uint32_t load_failures; /* failed read/install/verify */
  uint32_t evictions;     /* resident pages turned back into trap stubs */
  uint32_t busy;          /* faults that found the page already LOADING */
} code_vmem_stats_t;

typedef struct
{
  uint32_t           magic;
  uintptr_t          base;        /* executable arena base (4 KB aligned) */
  uint32_t           page_count;
  code_page_t*       pages;
  uint8_t            isa;         /* CODE_VMEM_ISA_ARM / _RISCV */
  uint8_t            reserved[3];
  void*              staging;     /* caller-owned 4 KB staging buffer */
  code_vmem_ops_t    ops;
  void*              ctx;
  uint32_t           free_pages;
  uint32_t           stubbed_pages;
  uint32_t           loading_pages;
  uint32_t           resident_pages;
  uint32_t           faulted_pages;
  uint32_t           alloc_spans;
  uint32_t           free_spans;
  uint32_t           faults;
  uint32_t           loads;
  uint32_t           load_failures;
  uint32_t           evictions;
  uint32_t           busy;
  uint32_t           evict_limit; /* max resident pages per owner; 0 = no auto eviction */
  uint32_t           clock;       /* monotonic LRU generation */
} code_vmem_t;

/* ARM Thumb UDF 0xDE00 repeated on every halfword; RISC-V 0x0000 (illegal
 * compressed/32-bit instruction) repeated on every halfword. */
uint16_t code_vmem_trap_halfword (uint8_t isa);

/* Initialise an arena. pages[] must hold page_count descriptors; staging
 * must point to a writable 4 KB buffer. Returns CODE_VMEM_OK or an error. */
int code_vmem_init (code_vmem_t* vm, uintptr_t base, uint32_t page_count,
                    code_page_t* pages, uint8_t isa, void* staging,
                    const code_vmem_ops_t* ops, void* ctx);

/* Admit a live app and reserve a contiguous span of page_count pages. The
 * span is filled with trap stubs before it is returned. backing_base is
 * opaque; page i in the span gets backing_ref = backing_base + i. Returns
 * CODE_VMEM_E_NOSPACE when no contiguous run fits (the OS rejects exec). */
int code_vmem_alloc_span (code_vmem_t* vm, uint16_t owner,
                          uint32_t page_count, uint32_t backing_base,
                          uintptr_t* out_base);

/* Same as code_vmem_alloc_span, with an explicit instruction-set trap stub
 * for this span (a mixed-ISA system shares one arena between ARM and RISC-V
 * code). code_vmem_alloc_span uses vm->isa. */
int code_vmem_alloc_span_isa (code_vmem_t* vm, uint16_t owner,
                              uint32_t page_count, uint32_t backing_base,
                              uint8_t isa, uintptr_t* out_base);

/* Admit a span at a fixed arena address (4 KB aligned, inside the arena).
 * Used when persistent page images were linked once for that code run
 * address (for example a cached Flash-backed paged app). Returns
 * CODE_VMEM_E_NOSPACE if any page in the range is not FREE. */
int code_vmem_alloc_span_at (code_vmem_t* vm, uint16_t owner, uintptr_t base,
                             uint32_t page_count, uint32_t backing_base,
                             uintptr_t* out_base);

/* code_vmem_alloc_span_at with an explicit per-span trap-stub ISA. */
int code_vmem_alloc_span_at_isa (code_vmem_t* vm, uint16_t owner,
                                 uintptr_t base, uint32_t page_count,
                                 uint32_t backing_base, uint8_t isa,
                                 uintptr_t* out_base);

/* Mark an already-installed fixed page (for example .rodata copied into the
 * arena by the caller with install_page) as RESIDENT without a fault/load.
 * The page must be STUBBED in owner's span and is not read from backing. */
int code_vmem_mark_resident (code_vmem_t* vm, uint16_t owner,
                             uint32_t span_page);

/* Explicit overlay / multi-image support (Level 2A): remap a fixed page
 * window inside an existing owner's span to a new backing image. Pages
 * [first_span_page, first_span_page + slot_pages) are overwritten with
 * trap stubs (discarding the previous image, including any RESIDENT or
 * PINNED fixed pages), their descriptors keep owner/span_page and are
 * rewritten as STUBBED with isa and backing_ref = backing_base + local page
 * for the first used_pages pages. The remaining slot pages stay stubbed
 * with backing_ref = 0. The caller installs the new image's fixed pages and
 * calls code_vmem_mark_resident() for them; executable pages fault in from
 * the new backing on first fetch. The app must not execute from the window
 * while this runs. */
int code_vmem_remap_pages (code_vmem_t* vm, uint16_t owner,
                           uint32_t first_span_page, uint32_t slot_pages,
                           uint32_t used_pages, uint32_t backing_base,
                           uint8_t isa);

/* Pin/unpin a page against LRU eviction (mark_resident pins by default). */
int code_vmem_set_pinned (code_vmem_t* vm, uint16_t owner, uint32_t span_page,
                          int pinned);

/* Automatic per-owner resident-page limit: 0 disables eviction (default).
 * When non-zero, a successful page-in evicts the least-recently-used
 * non-pinned resident page of the same owner that passes can_evict(). */
int code_vmem_set_evict_limit (code_vmem_t* vm, uint32_t max_resident);

/* Explicitly turn one resident page back into a trap stub (returns
 * CODE_VMEM_E_NOTFOUND if the page is not RESIDENT). */
int code_vmem_evict_page (code_vmem_t* vm, uint16_t owner,
                          uint32_t span_page);

/* Evict the least-recently-used evictable resident page of owner (skipping
 * protect_span_page). Returns CODE_VMEM_E_NOTFOUND if none is evictable. */
int code_vmem_evict_lru (code_vmem_t* vm, uint16_t owner,
                         uint32_t protect_span_page);

/* Free an owner's complete span, refill it with trap stubs, and return the
 * pages to the free pool. Returns CODE_VMEM_E_NOTFOUND if owner is absent. */
int code_vmem_free_span (code_vmem_t* vm, uint16_t owner);

/* Handle an instruction trap at pc. On CODE_FAULT_LOADED the caller must
 * return from the exception without changing PC so the instruction retries.
 * On CODE_FAULT_REAL the caller dispatches to the normal app fault path. */
code_fault_result_t code_vmem_fault (code_vmem_t* vm, uintptr_t pc);

/* Query helpers for admission/diagnostics and tests. */
int           code_vmem_span_info (const code_vmem_t* vm, uint16_t owner,
                                   uintptr_t* out_base, uint32_t* out_pages);
int           code_vmem_page_state (const code_vmem_t* vm, uintptr_t pc);
void          code_vmem_stats_get (const code_vmem_t* vm,
                                   code_vmem_stats_t* out);

/* Standard CRC-32 (IEEE 802.3, polynomial 0xEDB88320) used for optional
 * persistent page-image manifests (page checksums). */
uint32_t code_vmem_crc32 (const void* data, uint32_t len);

/* The descriptor is kept compact for PSRAM metadata (+4 KB staging). */
#if defined(__cplusplus)
static_assert (sizeof (code_page_t) <= 16u,
               "code_page_t must fit the 16-byte metadata budget");
#else
_Static_assert (sizeof (code_page_t) <= 16u,
                "code_page_t must fit the 16-byte metadata budget");
#endif

#ifdef __cplusplus
}
#endif

#endif /* TLB_SMMU_CODE_VMEM_H */
