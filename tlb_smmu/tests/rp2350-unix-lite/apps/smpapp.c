/*
 * smpapp.c - Multi-threaded Cortex-M33 PIC userland app (/SMPAPP.BIN).
 *
 * Demonstrates Feature 1 + Feature 2 together:
 *   - Runs UNPINNED across BOTH Core 0 and Core 1 inside ONE private 256 MB
 *     ASID virtual address space!
 *   - Maps a private 8 MB virtual array at 0x60000000.
 *   - Spawns a worker thread via sys->thread_create(worker_fn, ...) that shares
 *     the exact same 8 MB private ASID mapping.
 *   - Main thread (t0) writes/verifies pages 0..7 (0..3.5 MB) while worker
 *     thread (t1) concurrently writes/verifies pages 8..15 (4..7.5 MB).
 *   - Both threads print live progress via sys->puts() -> routed automatically
 *     to this process's own virtual terminal channel (proc0 or proc1) in mux.py!
 *   - Main thread joins worker, verifies BOTH halves, unmaps 8 MB, exits 0x4xx.
 */

#include "../unix_abi.h"

int app_entry (const unix_api_t* sys, uint32_t arg);

__attribute__ ((section (".upic_header"), used))
const upic_header_t g_hdr = {
  UPIC_MAGIC,
  16u, /* entry_offset: .text.app_entry starts right after 16-byte header */
  0u,
  4u
};

/* Helper: emit "[SMPAPP t<tid>] cpu=<c> step=<s>\n" using stack-only PIC chars. */
static void
emit_step (const unix_api_t* sys, char tid_ch, uint32_t cpu, uint32_t step)
{
  char line[36];
  line[0]  = '['; line[1]  = 'S'; line[2]  = 'M'; line[3]  = 'P';
  line[4]  = 'A'; line[5]  = 'P'; line[6]  = 'P'; line[7]  = ' ';
  line[8]  = 't'; line[9]  = tid_ch; line[10] = ']'; line[11] = ' ';
  line[12] = 'c'; line[13] = 'p'; line[14] = 'u'; line[15] = '=';
  line[16] = (char)('0' + (cpu & 1u));
  line[17] = ' '; line[18] = 's'; line[19] = 't'; line[20] = 'e';
  line[21] = 'p'; line[22] = '='; line[23] = (char)('0' + (step % 10u));
  line[24] = '\n'; line[25] = '\0';
  sys->puts (line);
}

/* Worker thread (t1): operates on upper half (pages 8..15 of 0x60000000). */
static __attribute__ ((noinline)) int
worker_fn (const unix_api_t* sys, uint32_t arg)
{
  volatile uint32_t* arr  = (volatile uint32_t*)0x60000000u;
  uint32_t           asid = sys->getasid ();
  uint32_t           sig  = 0xBB000000u | (asid << 16) | (arg & 0xFFFFu);

  for (uint32_t round = 0u; round < 4u; ++round)
    {
      uint32_t cpu = sys->getcpu ();
      emit_step (sys, '1', cpu, round);
      for (uint32_t k = 0u; k < 2u; ++k)
        {
          uint32_t page = 8u + round * 2u + k;
          uint32_t idx  = page * (512u * 256u); /* 512 KB stride in uint32_t */
          arr[idx]      = sig ^ page;
          arr[idx + 3]  = ~(sig ^ page);
        }
      /* Short compute burst (~4 ms @ 250 MHz) so both cores stay busy in parallel. */
      for (volatile uint32_t spin = 0u; spin < 120000u; ++spin)
        {
        }
      sys->sleep_ms (15u);
    }

  uint32_t bad = 0u;
  for (uint32_t page = 8u; page < 16u; ++page)
    {
      uint32_t idx = page * (512u * 256u);
      if (arr[idx] != (sig ^ page) || arr[idx + 3] != ~(sig ^ page))
        bad++;
    }
  return (bad == 0u) ? 0 : -10;
}

__attribute__ ((section (".text.app_entry"), used))
int
app_entry (const unix_api_t* sys, uint32_t arg)
{
  uint32_t pid  = sys->getpid ();
  uint32_t cpu  = sys->getcpu ();
  uint32_t asid = sys->getasid ();

  void* p = sys->mmap ((void*)0x60000000u, 8u << 20, U_PROT_RW,
                       U_MAP_ANON | U_MAP_FIXED);
  if (p == U_MAP_FAILED)
    return -1;

  /* Print banner: "[SMPAPP] pid=X asid=Y cpu=C 8MB\n" (stack-only PIC). */
  char hdr[40];
  hdr[0]  = '['; hdr[1]  = 'S'; hdr[2]  = 'M'; hdr[3]  = 'P';
  hdr[4]  = 'A'; hdr[5]  = 'P'; hdr[6]  = 'P'; hdr[7]  = ']';
  hdr[8]  = ' '; hdr[9]  = 'p'; hdr[10] = 'i'; hdr[11] = 'd';
  hdr[12] = '='; hdr[13] = (char)('0' + (pid % 10u));
  hdr[14] = ' '; hdr[15] = 'a'; hdr[16] = 's'; hdr[17] = 'i';
  hdr[18] = 'd'; hdr[19] = '='; hdr[20] = (char)('0' + (asid % 10u));
  hdr[21] = ' '; hdr[22] = 'c'; hdr[23] = 'p'; hdr[24] = 'u';
  hdr[25] = '='; hdr[26] = (char)('0' + (cpu & 1u));
  hdr[27] = ' '; hdr[28] = '8'; hdr[29] = 'M'; hdr[30] = 'B';
  hdr[31] = '\n'; hdr[32] = '\0';
  sys->puts (hdr);

  /* Spawn unpinned worker thread sharing this exact 8 MB ASID space! */
  int tid = sys->thread_create (worker_fn, arg);
  if (tid < 0)
    {
      sys->munmap (p, 8u << 20);
      return -2;
    }

  volatile uint32_t* arr  = (volatile uint32_t*)p;
  uint32_t           sig0 = 0xAA000000u | (asid << 16) | (arg & 0xFFFFu);
  uint32_t           sig1 = 0xBB000000u | (asid << 16) | (arg & 0xFFFFu);

  /* Main thread (t0) operates on lower half (pages 0..7) in parallel with t1! */
  for (uint32_t round = 0u; round < 4u; ++round)
    {
      uint32_t c0 = sys->getcpu ();
      emit_step (sys, '0', c0, round);
      for (uint32_t k = 0u; k < 2u; ++k)
        {
          uint32_t page = round * 2u + k;
          uint32_t idx  = page * (512u * 256u);
          arr[idx]      = sig0 ^ page;
          arr[idx + 3]  = ~(sig0 ^ page);
        }
      /* Short compute burst (~4 ms @ 250 MHz) so both cores stay busy in parallel. */
      for (volatile uint32_t spin = 0u; spin < 120000u; ++spin)
        {
        }
      sys->sleep_ms (15u);
    }

  int wrc = sys->thread_join (tid);

  /* Verify BOTH t0's lower half AND t1's upper half from t0! */
  uint32_t bad = (wrc == 0) ? 0u : 1u;
  for (uint32_t page = 0u; page < 8u; ++page)
    {
      uint32_t idx = page * (512u * 256u);
      if (arr[idx] != (sig0 ^ page) || arr[idx + 3] != ~(sig0 ^ page))
        bad++;
    }
  for (uint32_t page = 8u; page < 16u; ++page)
    {
      uint32_t idx = page * (512u * 256u);
      if (arr[idx] != (sig1 ^ page) || arr[idx + 3] != ~(sig1 ^ page))
        bad++;
    }

  char done[32];
  done[0]  = '['; done[1]  = 'S'; done[2]  = 'M'; done[3]  = 'P';
  done[4]  = 'A'; done[5]  = 'P'; done[6]  = 'P'; done[7]  = ']';
  done[8]  = ' '; done[9]  = 't'; done[10] = '0'; done[11] = '+';
  done[12] = 't'; done[13] = '1'; done[14] = ' '; done[15] = '8';
  done[16] = 'M'; done[17] = 'B'; done[18] = ' ';
  done[19] = bad ? 'F' : 'O'; done[20] = bad ? 'A' : 'K';
  done[21] = '\n'; done[22] = '\0';
  sys->puts (done);

  sys->munmap (p, 8u << 20);
  return (bad == 0u) ? (int)(0x400u + asid) : -3;
}
