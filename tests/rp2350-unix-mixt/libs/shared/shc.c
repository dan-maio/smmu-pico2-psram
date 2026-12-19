/*
 * shc.c - shc-arm.lib / shc-riscv.lib: a shared C library, with an
 * initialised global (its value at each process's start is 7).
 *
 * The .unix_share marker asks exec to link it as an SMMU-aliased globally
 * shared library (docs/libraries.md, PIC.md section 8): one fixed-address
 * code copy in flash for every slot, its writable data at a fixed virtual
 * address in 0x6F000000-0x6FEFFFFF mapped copy-on-write per process. The
 * global s_base is therefore private to each process while all processes
 * execute the same code bytes.
 */
#include <stdint.h>

__attribute__ ((section (".unix_share"), used))
static const char shc_share_marker[] = "unix-smmu-share-1";

static uint32_t s_base = 7u;

uint32_t shc_sum (uint32_t a, uint32_t b) { return s_base + a + b; }
uint32_t shc_bump (void) { return ++s_base; }
uint32_t shc_addr (void) { return (uint32_t) (uintptr_t) &s_base; }
