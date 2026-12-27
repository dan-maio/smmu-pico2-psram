/*
 * guest_bridge.h - Shared SRAM mailbox between Core 0 (Root Kernel, ARM or
 *                  Hazard3 RISC-V) and Core 1 (Guest Supervisor, Hazard3 RV32
 *                  or ARM Cortex-M33) at fixed address 0x2007F000.
 *
 * Included by BOTH arm-none-eabi-gcc/g++ and riscv-none-elf-gcc/g++!
 * Both CPUs are 32-bit Little-Endian (ILP32), so struct layout is identical.
 */

#ifndef RP2350_GUEST_BRIDGE_H_
#define RP2350_GUEST_BRIDGE_H_

#include <stdint.h>

/* Core 1 guest supervisor placement (top of 512 KB main SRAM, below Scratch X/Y):
 *   - Hazard3 RV32 supervisor (under ARM Root): 0x2007C000 (8 KB), its C++
 *     runtime in flash at 0x103F0000 (64 KB slot in the ARM root's image)
 *   - ARM Cortex-M33 supervisor (under RV32 Root): 0x2007A000 (20 KB)
 *   - Shared RPC mailbox (both roots):          0x2007F000 (1 KB)
 *   - Guest supervisor stack top (both roots):  0x20080000 (3 KB)
 */
#define RV_SUP_BASE         0x2007C000u
#define RV_SUP_ENTRY        0x2007C200u
#define RV_SUP_XIP_BASE     0x103F0000u
#define RV_SUP_XIP_SIZE     0x10000u
#define RV_SUP_EXPORTS_PTR  (RV_SUP_BASE + 0x1F8u) /* rv_sup_exports.h table */
#define RV_SUP_API_PTR      (RV_SUP_BASE + 0x1FCu) /* &g_rv_api */
#define RV_SUP_ALIVE_MAGIC  0x52563332u /* "RV32" */

#define ARM_SUP_BASE        0x2007A000u
#define ARM_SUP_ALIVE_MAGIC 0x41524D33u /* "ARM3" */

#define GUEST_BRIDGE_ADDR   0x2007F000u
#define GUEST_SUP_STACK_TOP 0x20080000u

/* Back-compat aliases for rv_sup.c */
#define RV_BRIDGE_ADDR      GUEST_BRIDGE_ADDR
#define RV_SUP_STACK_TOP    GUEST_SUP_STACK_TOP

#include "os_config.h" /* generated from os_config.json */
#define RV_MAX_TASKS        GUEST_MAX_TASKS

/* RPC operation codes (Core 1 Guest Supervisor -> Core 0 Root proxy thread). */
enum
{
  RV_RPC_NONE          = 0u,
  /* 1-3: puts, put_hex, put_dec go through RV_RPC_CALL */
  RV_RPC_MMAP          = 4u,
  RV_RPC_MUNMAP        = 5u,
  RV_RPC_MPROTECT      = 6u,
  RV_RPC_VMALLOC       = 7u,
  RV_RPC_VFREE         = 8u,
  RV_RPC_GETPID        = 9u,
  RV_RPC_GETASID       = 10u,
  RV_RPC_WRITE_FILE    = 11u,
  RV_RPC_READ_FILE     = 12u,
  RV_RPC_SHM_OPEN      = 13u,
  RV_RPC_SHM_CLOSE     = 14u,
  RV_RPC_SHM_UNLINK    = 15u,
  RV_RPC_GETC_NONBLOCK = 16u, /* rpc_ret=byte, -1: none yet, -2: the end */
  /* Virtual memory fault emulation (0x60000000 - 0x6FFFFFFF via libtlb_smmu) */
  RV_RPC_VMEM_READ     = 20u, /* a0=va, a1=size(1/2/4) -> rpc_out=val */
  RV_RPC_VMEM_WRITE    = 21u, /* a0=va, a1=size(1/2/4), a2=val */
  RV_RPC_VMEM_AMO      = 22u, /* a0=va, a1=funct5, a2=operand -> rpc_out=old */
  RV_RPC_VMEM_LR       = 23u, /* a0=va -> rpc_out=val (sets Core 1 excl) */
  RV_RPC_VMEM_SC       = 24u, /* a0=va, a1=val -> rpc_out=status (0=ok,1=fail) */
  RV_RPC_VREAD         = 25u, /* a0=va, a1=dst (SRAM), a2=len */
  RV_RPC_VWRITE        = 26u, /* a0=va, a1=src (SRAM), a2=len */
  RV_RPC_FLASH_MAP     = 27u, /* a0=name -> rpc_out=XIP address, rpc_ret=size */
  RV_RPC_FLASH_MMAP    = 28u, /* a0=name, a1=1: writable (copy-on-write)
                                 -> rpc_out=VA, rpc_ret=size */
  RV_RPC_HEAP_GROW     = 29u, /* a0=bytes needed -> rpc_out=a new heap region
                                 for the task, rpc_ret=its size (<= 0: none);
                                 the OS frees it when the process ends */
  RV_RPC_CALL          = 30u, /* a0=U_CALL_* (unix_abi.h), a1..a3 -> rpc_ret;
                                 -U_EAGAIN: ask again later (it never waits) */
};

/* Operations of RV_RPC_CALL besides unix_abi.h's U_CALL_*. */
#define GUEST_CALL_PUT_HEX 64u /* prefix, value */
#define GUEST_CALL_PUT_DEC 65u

enum
{
  RV_TASK_IDLE    = 0u,
  RV_TASK_RUNNING = 1u,
  RV_TASK_DONE    = 2u
};

typedef struct rv_task_slot
{
  uint32_t          code_addr;
  uint32_t          entry_off;
  uint32_t          arg;
  uint32_t          stack_top;
  volatile uint32_t cmd;       /* Core 0 writes 1 to start, Core 1 clears to 0 */
  volatile uint32_t state;     /* RV_TASK_IDLE / RUNNING / DONE */
  volatile int32_t  exit_code; /* set by Core 1 before state = DONE */
  volatile uint32_t stop_req;  /* Core 0 writes 1 to kill/stop, 2 to end it
                                  by force (kill -9) */
  /* Set by Core 0: the slot heap (arm_sup), the app's constructors and
   * destructors (both supervisors) and its ARM unwind table (arm_sup). */
  uint32_t          heap_lo;     /* [heap_lo, heap_hi): the app's heap */
  uint32_t          heap_hi;
  uint32_t          init_base;   /* .init_array: address, entries */
  uint32_t          init_count;
  uint32_t          fini_base;   /* .fini_array */
  uint32_t          fini_count;
  uint32_t          exidx_base;  /* sorted .ARM.exidx table, entries */
  uint32_t          exidx_count;
  /* Its libraries (docs/libraries.md), set by Core 0: the header of the
   * slot's library window (lib_hdr_t; 0: none), where their code starts
   * (it follows the app's) and their sorted .ARM.exidx table (ARM). */
  uint32_t          lib_hdr;
  uint32_t          lib_code;
  uint32_t          lib_exidx_base;
  uint32_t          lib_exidx_count;
  uint32_t          stack_lo;    /* the bottom of its stack (the stack check) */
  uint32_t          user[8];     /* user mode (exec -u), 0: privileged; else what it may
                                    * touch (its block, its stack, its globals block, its
                                    * library window): arm_sup's MPU regions 1..3 and the
                                    * window (RBAR, RLAR each), rv_sup's [lo, hi) pairs, >> 2 */
} rv_task_slot_t;
/* rv_bridge.h (rv_sup, the ARM root) and guest_bridge.h (arm_sup) describe
 * the same mailbox: keep both in step. */
#ifdef __cplusplus
static_assert (sizeof (rv_task_slot_t) == 116u, "rv_task_slot_t layout");
#else
_Static_assert (sizeof (rv_task_slot_t) == 116u, "rv_task_slot_t layout");
#endif

/* The start of a slot's library window (PSRAM): what libraries need at
 * run time, written by Core 0 when it loads them. sys: libunix's
 * __unix_sys of the libraries (the API table: the OS's for a native app;
 * a guest's supervisor writes its own before the constructors); then
 * nlibs entries in constructor order (a library after those it imports
 * from), and their unwind tables. The libraries' globals follow the
 * header. */
#define LIB_HDR_MAX 16u /* libraries in one app's group (scl::reloc MAX_SET) */
typedef struct lib_hdr
{
  uint32_t sys;
  uint32_t nlibs;
  struct
  {
    uint32_t init_base, init_count; /* .init_array: address, entries */
    uint32_t fini_base, fini_count; /* .fini_array */
  } rt[LIB_HDR_MAX];
  /* The libraries' code ranges that have a sorted .ARM.exidx table (an
   * ARM guest's unwinder, arm_sup: a shared library has its own range). */
  uint32_t nx;
  struct
  {
    uint32_t code, size;   /* [code, code + size) */
    uint32_t exidx, count; /* the table, its 8-byte entries */
  } x[LIB_HDR_MAX];
} lib_hdr_t;

typedef struct rv_bridge
{
  volatile uint32_t sup_alive;    /* Core 1 sets RV32/ARM3 magic on ready */
  volatile uint32_t sup_halt_req; /* Core 0 sets 1 before switching Core 1 back */
  volatile uint32_t sup_halted;   /* Core 1 sets 1 when parked in wfi */
  volatile uint32_t fault_count;  /* emulated 0x60xxxxxx trap count on Core 1 */
  volatile uint32_t bad_mcause;   /* non-zero if unhandled guest fault occurred */
  volatile uint32_t bad_mepc;
  volatile uint32_t bad_va;
  volatile uint32_t bad_insn;

  rv_task_slot_t    tasks[RV_MAX_TASKS];

  /* Single-outstanding RPC mailbox (Core 1 bumps req_seq, Core 0 bumps ack_seq). */
  volatile uint32_t rpc_req_seq;
  volatile uint32_t rpc_ack_seq;
  uint32_t          rpc_slot;
  uint32_t          rpc_op;
  uint32_t          rpc_a0;
  uint32_t          rpc_a1;
  uint32_t          rpc_a2;
  uint32_t          rpc_a3;
  int32_t           rpc_ret;
  uint32_t          rpc_out;
} rv_bridge_t;
/* The mailbox has 1 KB (guest_max_tasks, os_config.json). */
#ifdef __cplusplus
static_assert (sizeof (rv_bridge_t) <= 1024u, "rv_bridge_t: too many guest tasks for the 1 KB mailbox");
#else
_Static_assert (sizeof (rv_bridge_t) <= 1024u, "rv_bridge_t: too many guest tasks for the 1 KB mailbox");
#endif

#define RV_BRIDGE    ((rv_bridge_t*)(uintptr_t)GUEST_BRIDGE_ADDR)
#define GUEST_BRIDGE RV_BRIDGE

#endif /* RP2350_GUEST_BRIDGE_H_ */
