/*
 * bigcpp.h - the parts of the bigcpp app (main.cpp runs them in turn).
 * Each part returns its failed checks and counts its checks in *checks.
 */
#ifndef BIGCPP_H_
#define BIGCPP_H_

#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif
#include <stddef.h>
#include <stdint.h>

/* check: one result against its expected value (prints a failure). */
int check (const char* what, uint32_t got, uint32_t want, unsigned* checks);

int script_run (const char* src, int32_t* out, uint32_t* steps); /* interp.cpp */

int part_interp (unsigned* checks); /* scripts.cpp: the interpreter */
int part_data (unsigned* checks);   /* data.cpp: 2 MB of records in VMEM */
int part_text (unsigned* checks);   /* text.cpp: text in VMEM, bclz + bcsha */
int part_num (unsigned* checks);    /* num.cpp: bcmath FFT and solver */

#endif
