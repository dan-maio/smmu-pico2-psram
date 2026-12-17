/*
 * uos_smp.h - RP2350 + µOS++ IIIe SMP one-call integration for tlb_smmu.
 *
 * Wires:
 *   - RP2350 SIO hardware spinlock 31 for tlb_port_lock/unlock
 *     (µOS++ kernel uses spinlock 0, UART uses spinlock 1)
 *   - Automatic per-thread address space lookup via
 *     os::rtos::scheduler::current_thread_[cpu] (zero context-switch hook!)
 *   - Core 1 MPU + DWT bring-up helper
 *   - One-call init with either 8 MB PSRAM swap or 1 GB microSD swap
 *     (automatically cleans microSD swap on startup!)
 */

#ifndef TLB_SMMU_UOS_SMP_H_
#define TLB_SMMU_UOS_SMP_H_

#include <tlb_smmu/backend.h>
#include <tlb_smmu/posix.h>
#include <tlb_smmu/tlb_smmu.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
  TLB_SWAP_NONE   = 0,
  TLB_SWAP_PSRAM  = 1, /* QSPI PSRAM swap: from TLB_PSRAM_SWAP_OFF to 8 MB (6.5 MB by default) */
  TLB_SWAP_SDCARD = 2, /* up to 1 GB microSD MBR Partition 2 (cleaned at boot!) */
  TLB_SWAP_TIERED = 3  /* PSRAM fast tier (6.5 MB by default) + 1 GB microSD cold spill */
} tlb_swap_kind_t;

typedef struct tlb_uos_cfg
{
  uint32_t        window_base;    /* 0 -> default 0x60000000 */
  uint32_t        window_size;    /* 0 -> default 256 MB (0x10000000) */
  void*           frames;         /* 4 KB-aligned SRAM frame pool */
  uint32_t        nframes;        /* number of 4 KB SRAM frames */
  tlb_l2_table_t* l2_pool;        /* NULL -> auto-place L2 pool in PSRAM (512 KB = 256 MB!) */
  uint32_t        nl2_tables;     /* 0 -> default 256 tables in PSRAM (or caller count) */
  tlb_swap_kind_t swap_kind;
  uint32_t        max_swap_bytes; /* 0 -> all of the PSRAM tier (6.5 MB by default) or 1 GB (SD) */
  bool            clean_sd_swap;  /* true -> call tlb_sd_clean_swap() at boot */
  uint32_t        malloc_vram_threshold; /* >0 -> route malloc/new >= N bytes to VRAM */
} tlb_uos_cfg_t;

/* One-call µOS++ IIIe SMP + RP2350 initialization (installs MPU on Core 0,
 * auto-maps linker .vram_bss/.vram_data sections, and optionally hooks
 * malloc/free + C++ new/delete >= malloc_vram_threshold into VRAM). */
int tlb_uos_smp_init (const tlb_uos_cfg_t* cfg, tlb_sd_info_t* sd_out);

/* Enable or adjust the Linux-style MMAP_THRESHOLD routing for standard C
 * malloc()/free() and C++ new/delete via µOS++ estd::pmr::default_resource.
 * Allocations < threshold stay in fast SRAM; >= threshold use tlb_vmalloc_global(). */
void tlb_uos_enable_vram_heap (size_t threshold_bytes);

/* One-call Core 1 bring-up: creates Core 1's idle thread, launches Core 1
 * into the µOS++ IIIe SMP scheduler, and enables inter-core IPIs. */
void tlb_uos_smp_launch_core1 (void);

/* Hot-switch Core 1 back to ARM Cortex-M33 SMP (after running Hazard3 RISC-V):
 * sets ARCHSEL=0, resets Core 1, relaunches port_smp_secondary_start, reinstalls
 * Core 1's MPU + DWT, and re-enables SIO FIFO IPIs. */
void tlb_uos_smp_relaunch_core1_arm (void);

/* Hot-switch Core 1 back to Hazard3 RISC-V SMP (after running ARM guest apps
 * under RISC-V root): sets ARCHSEL=3, resets Core 1, relaunches
 * port_smp_secondary_start, and reinstalls Core 1's locked PMP trap window. */
void tlb_uos_smp_relaunch_core1_rv (void);

/* Temporarily park Core 1 in its SRAM idle loop with interrupts masked,
 * for a flash write (XIP is off then). Core 0: request, wait for the ack,
 * do the write, release, wait for the ack to drop. Core 1 must be an
 * online native CPU (not a guest) and its idle thread must be running. */
void tlb_uos_core1_park_request (void);
bool tlb_uos_core1_park_acked (void);
void tlb_uos_core1_park_release (void);

/* Call once on Core 1 after Core 1 starts (enables DWT + installs Core 1 MPU). */
int tlb_uos_smp_core1_init (void);

/* Bind / unbind a µOS++ thread pointer (os::rtos::thread*) to a private
 * tlb_space_t. Whenever that thread runs on Core 0 OR Core 1, faults in the
 * virtual window automatically resolve through its private ASID space! */
int  tlb_uos_bind_thread (void* uos_thread, tlb_space_t* sp);
void tlb_uos_unbind_thread (void* uos_thread);

/* Board status & utilities exposed by the RP2350 µOS++ glue. */
bool     tlb_uos_psram_ok (void);
uint32_t tlb_uos_psram_hz (void);
bool     tlb_uos_tiered_stats (tlb_tiered_stats_t* out);
uint32_t tlb_uos_core_cycles (void); /* DWT CYCCNT on calling core */
void     tlb_uos_flush_core1_fault (void);
void     tlb_uos_set_semihosting (bool enable);

#ifdef __cplusplus
}
#endif

#endif /* TLB_SMMU_UOS_SMP_H_ */
