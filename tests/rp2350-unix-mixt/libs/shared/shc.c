/*
 * shc.c - shc-arm.lib / shc-riscv.lib: a shared C library, with an
 * initialised global (its value at each process's start is 7).
 */
#include <stdint.h>

static uint32_t s_base = 7u;

uint32_t shc_sum (uint32_t a, uint32_t b) { return s_base + a + b; }
uint32_t shc_bump (void) { return ++s_base; }
