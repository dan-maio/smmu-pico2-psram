/*
 * unix_abi.h - The system-call table and argument block of the .ELF apps
 *              (ARM and RISC-V) on rp2350-unix-lite / -mixt. Apps use it
 *              through libunix (libunix/unix.h).
 *
 * Processes run UNPINNED across both Cortex-M33 cores (Core 0 + Core 1) and
 * can spawn worker threads via thread_create()/thread_join() sharing the
 * same private 256 MB ASID virtual address space. Output via puts()/put_*()
 * routes automatically to the calling process's own virtual terminal channel!
 */

#ifndef RP2350_UNIX_ABI_H_
#define RP2350_UNIX_ABI_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Protection & mmap flags (mirrors tlb_smmu/posix.h). */
#define U_PROT_NONE  0x0u
#define U_PROT_READ  0x1u
#define U_PROT_WRITE 0x2u
#define U_PROT_RW    (U_PROT_READ | U_PROT_WRITE)

#define U_MAP_ANON    (1u << 0)
#define U_MAP_PRIVATE (1u << 1)
#define U_MAP_SHARED  (1u << 2)
#define U_MAP_FIXED   (1u << 3)
#define U_MAP_GUARD   (1u << 6)
#define U_MAP_FAILED  ((void*)(uintptr_t)-1)

/* POSIX-style named Shared Memory (IPC) flags (mirrors tlb_smmu/posix.h). */
#define U_SHM_CREAT   (1u << 0)
#define U_SHM_EXCL    (1u << 1)
#define U_SHM_TRUNC   (1u << 2)

/* What an app needs from the SRAM pool (UNIX_APP_NEEDS in unix.h): a
 * record in the section .unix_needs of its file, read by exec. A field
 * left 0 takes the OS's default (os_config.json). Sizes in bytes. */
#define UNIX_NEEDS_MAGIC   0x4E58554Eu /* "NUXN" */
#define UNIX_NEEDS_VERSION 2u
typedef struct unix_needs
{
  uint32_t magic;        /* UNIX_NEEDS_MAGIC */
  uint32_t version;      /* UNIX_NEEDS_VERSION (1: no overlay_pages field) */
  uint32_t stack;        /* main-thread stack (at most 64 KB) */
  uint32_t heap;         /* initial malloc / new heap (both ISAs; guests grow via RV_RPC_HEAP_GROW) */
  uint32_t thread_stack; /* second-thread stack, taken at thread_create (at most 64 KB) */
  uint32_t flags;        /* UNIX_CODE_IN_SRAM / UNIX_CODE_PAGED / UNIX_CODE_OVERLAY */
  uint32_t overlay_pages; /* UNIX_CODE_PAGED: reserved Level-2A overlay window pages */
} unix_needs_t;
/* flags: load the whole app (code too) into its SRAM pool block, never
 * into the PSRAM app area or the flash code cache (SRAM speed; no
 * libraries, which need the app area). */
#define UNIX_CODE_IN_SRAM (1u << 0)

/* Opt-in demand-paged native or guest app code: when code_arena_kb > 0 the
 * app's executable .text pages are linked for an arena span, kept in a
 * Flash app-store backing extent (or an SRAM arena block on the no-PSRAM
 * port), and loaded on first instruction fetch via the trap-stub page path.
 * Read-only sections stay resident in their arena pages; the app must have
 * no .lib imports. Requires a linker layout with .text page-separated from
 * .rodata (see tests/rp2350-unix-mixt/paged/). Guests fault through
 * RV_RPC_CODE_FAULT and may reserve a trailing overlay window. */
#define UNIX_CODE_PAGED (1u << 1)

/* Level-2A explicit overlay image (loaded with sys->overlay_load(name), not
 * exec'd directly): self-contained page-separated code/rodata linked for
 * the parent paged app's reserved overlay window; no writable data or .lib
 * imports. The parent must reserve pages with .overlay_pages. */
#define UNIX_CODE_OVERLAY (1u << 2)

struct unix_api;
typedef int (*upic_thread_fn) (const struct unix_api* sys, uint32_t arg);

/* Syscall table passed to app_entry(const unix_api_t* sys, uint32_t arg). */
typedef struct unix_api
{
  void     (*puts) (const char* s);
  void     (*put_hex) (const char* prefix, uint32_t val);
  void     (*put_dec) (const char* prefix, uint32_t val);
  void*    (*mmap) (void* addr, size_t len, uint32_t prot, uint32_t flags);
  int      (*munmap) (void* addr, size_t len);
  int      (*mprotect) (void* addr, size_t len, uint32_t prot);
  void*    (*vmalloc) (size_t bytes);
  void     (*vfree) (void* ptr);
  uint32_t (*getpid) (void);
  uint32_t (*getcpu) (void);
  uint32_t (*getasid) (void);
  uint32_t (*cycles) (void);
  int      (*write_file) (const char* name83, const void* data, uint32_t len);
  int      (*read_file) (const char* name83, void* dst, uint32_t max_len,
                         uint32_t* out_len);
  void     (*yield) (void);
  /* Multi-threading inside the same private ASID space (unpinned SMP!). */
  int      (*thread_create) (upic_thread_fn fn, uint32_t arg);
  int      (*thread_join) (int tid);
  void     (*sleep_ms) (uint32_t ms);
  /* Non-zero once kernel requests graceful stop (e.g. Ctrl-C in shell). */
  int      (*should_stop) (void);
  /* POSIX-style named Shared Memory (1 MB global IPC region @ 0x6FF00000). */
  void*    (*shm_open) (const char* name, size_t bytes, uint32_t flags);
  int      (*shm_close) (const char* name);
  int      (*shm_unlink) (const char* name);
  /* Interactive per-window keyboard input (from this process's dynamic PTY). */
  int      (*getc) (void);          /* blocking; returns 0..255, or -1 on kill */
  int      (*getc_nonblock) (void); /* non-blocking; returns 0..255, or -1 */
  /* Cross-ISA (ARM <-> Hazard3 RISC-V) hardware-coherent atomic fetch-add
   * in 0x60000000-0x6FFFFFFF VRAM/SHM (and SRAM), serialized by SIO lock 31! */
  uint32_t (*atomic_add) (volatile uint32_t* addr, uint32_t delta);
  /* Bulk copy between the VRAM window and a local (stack/SRAM) buffer:
   * one call per block instead of one trap per element. 0 = OK. */
  int      (*vread) (const void* va, void* dst, uint32_t len);
  int      (*vwrite) (void* va, const void* src, uint32_t len);
  /* Data files in the flash app store (steps 4-5): a direct XIP pointer,
   * or a read-only private VRAM view (0: no such file). */
  const void* (*flash_map) (const char* name, uint32_t* size);
  void*       (*flash_mmap) (const char* name, uint32_t* size);
  /* A private writable VRAM view (copy-on-write: a written page goes to
   * swap like any other; the file in flash never changes). */
  void*       (*flash_mmap_rw) (const char* name, uint32_t* size);
  /* Explicit overlay: load an overlay ELF (UNIX_CODE_OVERLAY) into this
   * paged app's reserved overlay window, replacing any previous overlay,
   * and return its entry point (or NULL on error). */
  void*       (*overlay_load) (const char* name);
} unix_api_t;

typedef int (*upic_entry_fn) (const unix_api_t* sys, uint32_t arg);

/* The second argument of app_entry: the address of the process's command
 * line, kept in its slot. libunix's crt0 turns it into main (argc, argv). */
#define UNIX_MAX_ARGS 8u
typedef struct unix_args
{
  uint32_t argc;                        /* 1..UNIX_MAX_ARGS */
  char*    argv[UNIX_MAX_ARGS + 1u];    /* argv[argc] = NULL */
  char     str[128];                    /* the strings argv points into */
} unix_args_t;

#ifdef __cplusplus
}
#endif

#endif /* RP2350_UNIX_ABI_H_ */
