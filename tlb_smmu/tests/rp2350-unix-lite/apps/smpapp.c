/*
 * smpapp.c - Infinite-loop multi-threaded Cortex-M33 PIC userland app
 *            (/SMPAPP.BIN).
 *
 * Runs UNPINNED across BOTH Core 0 and Core 1 inside ONE private 8 MB ASID
 * virtual address space (`0x60000000`), looping infinitely until Ctrl-C
 * (`sys->should_stop()`):
 *   - Main thread (t0) repeatedly writes & verifies lower 4 MB (pages 0..7)
 *   - Worker thread (t1) repeatedly writes & verifies upper 4 MB (pages 8..15)
 *   - Both threads print the live loop index (`iter=0, 1, 2, ...`) in addition
 *     to their thread/CPU/step/OK messages into this app's dynamic PTY!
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

/* Append unsigned decimal integer into stack buffer (pure PIC, zero libc). */
static unsigned
append_u32 (char* dst, unsigned pos, uint32_t v)
{
  char     tmp[12];
  unsigned n = 0u;
  do
    {
      tmp[n++] = (char)('0' + (v % 10u));
      v /= 10u;
    }
  while (v != 0u);
  while (n > 0u)
    dst[pos++] = tmp[--n];
  return pos;
}

/* Emit "[SMPAPP t<tid>] iter=<iter> cpu=<c> step=<s>\n" (stack-only PIC). */
static void
emit_step (const unix_api_t* sys, char tid_ch, uint32_t iter, uint32_t cpu,
           uint32_t step)
{
  char     line[52];
  unsigned pos = 0u;
  line[pos++]  = '['; line[pos++] = 'S'; line[pos++] = 'M'; line[pos++] = 'P';
  line[pos++]  = 'A'; line[pos++] = 'P'; line[pos++] = 'P'; line[pos++] = ' ';
  line[pos++]  = 't'; line[pos++] = tid_ch; line[pos++] = ']';
  line[pos++]  = ' '; line[pos++] = 'i'; line[pos++] = 't'; line[pos++] = 'e';
  line[pos++]  = 'r'; line[pos++] = '=';
  pos          = append_u32 (line, pos, iter);
  line[pos++]  = ' '; line[pos++] = 'c'; line[pos++] = 'p'; line[pos++] = 'u';
  line[pos++]  = '='; line[pos++] = (char)('0' + (cpu & 1u));
  line[pos++]  = ' '; line[pos++] = 's'; line[pos++] = 't'; line[pos++] = 'e';
  line[pos++]  = 'p'; line[pos++] = '=';
  pos          = append_u32 (line, pos, step);
  line[pos++]  = '\n';
  line[pos]    = '\0';
  sys->puts (line);
}

/* Emit "[SMPAPP t<tid>] iter=<iter> 4MB OK|FA\n" (stack-only PIC). */
static void
emit_iter_done (const unix_api_t* sys, char tid_ch, uint32_t iter, uint32_t bad)
{
  char     line[48];
  unsigned pos = 0u;
  line[pos++]  = '['; line[pos++] = 'S'; line[pos++] = 'M'; line[pos++] = 'P';
  line[pos++]  = 'A'; line[pos++] = 'P'; line[pos++] = 'P'; line[pos++] = ' ';
  line[pos++]  = 't'; line[pos++] = tid_ch; line[pos++] = ']';
  line[pos++]  = ' '; line[pos++] = 'i'; line[pos++] = 't'; line[pos++] = 'e';
  line[pos++]  = 'r'; line[pos++] = '=';
  pos          = append_u32 (line, pos, iter);
  line[pos++]  = ' '; line[pos++] = '4'; line[pos++] = 'M'; line[pos++] = 'B';
  line[pos++]  = ' ';
  line[pos++]  = bad ? 'F' : 'O';
  line[pos++]  = bad ? 'A' : 'K';
  line[pos++]  = '\n';
  line[pos]    = '\0';
  sys->puts (line);
}

/* Worker thread (t1): infinite loop on upper half (pages 8..15 of 0x60000000). */
static __attribute__ ((noinline)) int
worker_fn (const unix_api_t* sys, uint32_t arg)
{
  volatile uint32_t* arr       = (volatile uint32_t*)0x60000000u;
  uint32_t           asid      = sys->getasid ();
  uint32_t           total_bad = 0u;

  for (uint32_t iter = 0u; !sys->should_stop (); ++iter)
    {
      uint32_t sig = 0xBB000000u | (asid << 16) | ((arg + iter) & 0xFFFFu);
      for (uint32_t round = 0u; round < 4u && !sys->should_stop (); ++round)
        {
          uint32_t cpu = sys->getcpu ();
          emit_step (sys, '1', iter, cpu, round);
          for (uint32_t k = 0u; k < 2u; ++k)
            {
              uint32_t page = 8u + round * 2u + k;
              uint32_t idx  = page * (512u * 256u); /* 512 KB stride */
              arr[idx]      = sig ^ page;
              arr[idx + 3]  = ~(sig ^ page);
            }
          for (volatile uint32_t spin = 0u; spin < 100000u; ++spin)
            {
            }
          sys->sleep_ms (20u);
        }
      if (sys->should_stop ())
        break;

      uint32_t bad = 0u;
      for (uint32_t page = 8u; page < 16u; ++page)
        {
          uint32_t idx = page * (512u * 256u);
          if (arr[idx] != (sig ^ page) || arr[idx + 3] != ~(sig ^ page))
            bad++;
        }
      total_bad += bad;
      emit_iter_done (sys, '1', iter, bad);
      sys->sleep_ms (40u);
    }
  return (total_bad == 0u) ? 0 : -10;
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

  /* Print banner: "[SMPAPP] pid=X asid=Y cpu=C 8MB (Ctrl-C to stop)\n" */
  char     hdr[48];
  unsigned pos = 0u;
  hdr[pos++]   = '['; hdr[pos++] = 'S'; hdr[pos++] = 'M'; hdr[pos++] = 'P';
  hdr[pos++]   = 'A'; hdr[pos++] = 'P'; hdr[pos++] = 'P'; hdr[pos++] = ']';
  hdr[pos++]   = ' '; hdr[pos++] = 'p'; hdr[pos++] = 'i'; hdr[pos++] = 'd';
  hdr[pos++]   = '=';
  pos          = append_u32 (hdr, pos, pid);
  hdr[pos++]   = ' '; hdr[pos++] = 'a'; hdr[pos++] = 's'; hdr[pos++] = 'i';
  hdr[pos++]   = 'd'; hdr[pos++] = '=';
  pos          = append_u32 (hdr, pos, asid);
  hdr[pos++]   = ' '; hdr[pos++] = 'c'; hdr[pos++] = 'p'; hdr[pos++] = 'u';
  hdr[pos++]   = '='; hdr[pos++] = (char)('0' + (cpu & 1u));
  hdr[pos++]   = ' '; hdr[pos++] = '8'; hdr[pos++] = 'M'; hdr[pos++] = 'B';
  hdr[pos++]   = '\n';
  hdr[pos]     = '\0';
  sys->puts (hdr);

  /* Spawn unpinned worker thread sharing this exact 8 MB ASID space! */
  int tid = sys->thread_create (worker_fn, arg);
  if (tid < 0)
    {
      sys->munmap (p, 8u << 20);
      return -2;
    }

  volatile uint32_t* arr       = (volatile uint32_t*)p;
  uint32_t           total_bad = 0u;

  /* Main thread (t0): infinite loop on lower half (pages 0..7) in parallel! */
  for (uint32_t iter = 0u; !sys->should_stop (); ++iter)
    {
      uint32_t sig0 = 0xAA000000u | (asid << 16) | ((arg + iter) & 0xFFFFu);
      for (uint32_t round = 0u; round < 4u && !sys->should_stop (); ++round)
        {
          uint32_t c0 = sys->getcpu ();
          emit_step (sys, '0', iter, c0, round);
          for (uint32_t k = 0u; k < 2u; ++k)
            {
              uint32_t page = round * 2u + k;
              uint32_t idx  = page * (512u * 256u);
              arr[idx]      = sig0 ^ page;
              arr[idx + 3]  = ~(sig0 ^ page);
            }
          for (volatile uint32_t spin = 0u; spin < 100000u; ++spin)
            {
            }
          sys->sleep_ms (20u);
        }
      if (sys->should_stop ())
        break;

      uint32_t bad = 0u;
      for (uint32_t page = 0u; page < 8u; ++page)
        {
          uint32_t idx = page * (512u * 256u);
          if (arr[idx] != (sig0 ^ page) || arr[idx + 3] != ~(sig0 ^ page))
            bad++;
        }
      total_bad += bad;
      emit_iter_done (sys, '0', iter, bad);
      sys->sleep_ms (40u);
    }

  int wrc = sys->thread_join (tid);
  if (wrc != 0)
    total_bad++;

  char done[32];
  done[0]  = '['; done[1]  = 'S'; done[2]  = 'M'; done[3]  = 'P';
  done[4]  = 'A'; done[5]  = 'P'; done[6]  = 'P'; done[7]  = ']';
  done[8]  = ' '; done[9]  = 't'; done[10] = '0'; done[11] = '+';
  done[12] = 't'; done[13] = '1'; done[14] = ' '; done[15] = '8';
  done[16] = 'M'; done[17] = 'B'; done[18] = ' ';
  done[19] = total_bad ? 'F' : 'O';
  done[20] = total_bad ? 'A' : 'K';
  done[21] = '\n';
  done[22] = '\0';
  sys->puts (done);

  sys->munmap (p, 8u << 20);
  return (total_bad == 0u) ? (int)(0x400u + asid) : -3;
}
