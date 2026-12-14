/*
 * posix.h - Linux / POSIX-style virtual memory API on top of tlb_smmu.
 *
 * Provides familiar mmap / munmap / mprotect / msync / madvise / vmalloc /
 * vfree backed by the active thread's tlb_space_t (or global space when
 * no per-thread space is bound), with automatic virtual range allocation
 * (VMA allocator) and optional 4 KB guard pages.
 */

#ifndef TLB_SMMU_POSIX_H_
#define TLB_SMMU_POSIX_H_

#include <tlb_smmu/tlb_smmu.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TLB_MAP_FAILED ((void*)(uintptr_t)-1)

/* Linker-script VRAM placement attributes (auto-mapped by tlb_uos_smp_init):
 *   TLB_VRAM_BSS  - huge zero-initialized static arrays (demand-zero, 0 Flash)
 *   TLB_VRAM_DATA - initialized static arrays (stored in Flash, CoW in VRAM)
 */
#define TLB_VRAM_BSS  __attribute__ ((section (".vram_bss")))
#define TLB_VRAM_DATA __attribute__ ((section (".vram_data")))

/* mmap flags (Linux-compatible semantics). */
#define TLB_MAP_ANON      (1u << 0) /* anonymous demand-zero mapping */
#define TLB_MAP_PRIVATE   (1u << 1) /* Copy-on-Write (writes go to swap) */
#define TLB_MAP_SHARED    (1u << 2) /* writes flush back to backend */
#define TLB_MAP_FIXED     (1u << 3) /* map at exact addr */
#define TLB_MAP_DIRECT    (1u << 4) /* direct ROM/Flash pointer in `be_or_ptr` */
#define TLB_MAP_GLOBAL    (1u << 5) /* map in global shared kernel space */
#define TLB_MAP_GUARD     (1u << 6) /* leave 1 unmapped guard page after range */

/* madvise hints. */
#define TLB_MADV_NORMAL   0
#define TLB_MADV_WILLNEED 1 /* prefetch pages into SRAM */
#define TLB_MADV_DONTNEED 2 /* drop frames + swap slots (next read = zero/reload) */

/* Linux-like mmap:
 *   addr      = NULL (auto-allocate free VA range) or page-aligned hint/FIXED
 *   len       = byte length (rounded up to 4 KB pages)
 *   prot      = TLB_PROT_NONE / TLB_PROT_READ / TLB_PROT_RW
 *   flags     = TLB_MAP_ANON | TLB_MAP_PRIVATE | TLB_MAP_SHARED | ...
 *   be_or_ptr = const tlb_backend_t* (for backend) or const void* (TLB_MAP_DIRECT) or NULL
 *   offset    = byte offset into backend (page-aligned)
 * Returns virtual address pointer, or TLB_MAP_FAILED on error.
 */
void* tlb_mmap (void* addr, size_t len, uint32_t prot, uint32_t flags,
                const void* be_or_ptr, uint32_t offset);

int tlb_munmap (void* addr, size_t len);
int tlb_mprotect (void* addr, size_t len, uint32_t prot);
int tlb_msync (void* addr, size_t len);
int tlb_madvise (void* addr, size_t len, int advice);

/* Space-explicit variants (useful when setting up another thread's space). */
void* tlb_mmap_in (tlb_space_t* sp, void* addr, size_t len, uint32_t prot,
                   uint32_t flags, const void* be_or_ptr, uint32_t offset);
int   tlb_munmap_in (tlb_space_t* sp, void* addr, size_t len);

/* Linux-style vmalloc / vfree:
 * Allocates `bytes` (rounded to 4 KB) of demand-zero virtual memory in the
 * current space (or global space if unbound) with an automatic trailing 4 KB
 * guard page to catch buffer overflows!
 */
void* tlb_vmalloc (size_t bytes);
void* tlb_vmalloc_global (size_t bytes);
void  tlb_vfree (void* ptr);

#ifdef __cplusplus
}
#endif

#endif /* TLB_SMMU_POSIX_H_ */
