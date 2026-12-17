/*
 * cbk.c - cbk-arm.lib / cbk-riscv.lib: a library that imports from the
 * app (app_cb, app_tag: the app defines them), and from a shared library
 * (shc). The loader links it with the app (it cannot be shared), and shc
 * stays shared.
 */
#include <stdint.h>

extern uint32_t app_cb (uint32_t x); /* the app's */
extern uint32_t app_tag;             /* the app's */
uint32_t        shc_sum (uint32_t a, uint32_t b);

uint32_t cbk_calls;

/* app_cb (x) + app_tag + shc_sum (1, 2) (= 10) */
uint32_t
cbk_call (uint32_t x)
{
  cbk_calls++;
  return app_cb (x) + app_tag + shc_sum (1u, 2u);
}
