/*
 * main.cpp - RP2350-UnixLite: Native 250 MHz Dual-Core POSIX/Unix-Lite OS
 *            on µOS++ IIIe SMP + libtlb_smmu.a + FAT32 + PIC Dynamic Loader.
 *
 * Features:
 *   - Real FAT32 filesystem on MBR Partition 1 (29 GB) coexisting safely over
 *     SPI1 with 1 GB microSD swap on MBR Partition 2 (cleaned at boot!)
 *   - Dynamic PIC userland binary loader (reads /HELLO.BIN, /VMEM.BIN from
 *     FAT32 into executable SRAM slots -> full 250 MHz native execution!)
 *   - Per-process isolated 256 MB virtual address spaces (distinct ASIDs)
 *     bound to µOS++ IIIe SMP threads across Core 0 and Core 1
 *   - Standard C++ new[]/delete[] & C malloc()/free() >= 8 KB routed into
 *     256 MB VRAM + microSD swap + automatic guard pages
 *   - Interactive UART0 shell (`rp2350:/# `) + automated boot verification
 */

#include <cmsis-plus/rtos/os.h>

#include <bsp/rp2350.hpp>

#include <tlb_smmu/uos_smp.h>

#include "fat32.h"
#include "seed_apps.h"
#include "unix_abi.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace os::rtos;

#ifndef FRAMES_KB
#define FRAMES_KB 128u
#endif

#ifndef INTERACTIVE_SHELL
#define INTERACTIVE_SHELL 0
#endif

extern "C"
{
  void     aprintf (const char* fmt, ...);
  void     app_exit (int code);
  uint32_t app_cycles (void);
  uint32_t app_cpu_hz (void);
  uint32_t port_cpu_id (void);
}

/* -------------------------------------------------------------------------
 * Kernel state: 128 KB SRAM frame pool, 16 MB linker VRAM buffer, FAT32 vol
 * ------------------------------------------------------------------------- */

static uint8_t s_frames[FRAMES_KB << 10] __attribute__ ((aligned (4096)));

/* 16 MB linker-placed kernel VRAM scratch array (.vram_bss, 0 B SRAM at boot). */
TLB_VRAM_BSS static uint32_t g_kbuf_vram[4u << 20];

static fat32_vol_t g_fs;
static int         s_pass = 0;
static int         s_fail = 0;

static void
check (bool cond, const char* msg)
{
  if (cond)
    s_pass++;
  else
    {
      s_fail++;
      aprintf ("  [FAIL] %s\n", msg);
    }
}

/* -------------------------------------------------------------------------
 * Process table (2 simultaneous dual-core SMP PIC execution slots)
 * ------------------------------------------------------------------------- */

constexpr unsigned kMaxProcs = 2u;

struct proc_slot_t
{
  uint8_t       code[4096] __attribute__ ((aligned (32)));
  uint8_t       stack[4096] __attribute__ ((aligned (8)));
  tlb_space_t   space;
  thread*       th;
  char          name[16];
  uint32_t      pid;
  uint32_t      arg;
  unsigned      target_cpu;
  uint32_t      code_len;
  uint32_t      entry_off;
  volatile bool ready;
  volatile bool done;
  volatile int  exit_code;
  volatile bool active;
};

static proc_slot_t s_procs[kMaxProcs];
static uint32_t    s_next_pid = 1u;

/* Look up calling process slot by CPU ID (each core runs at most 1 user proc). */
static proc_slot_t*
current_proc (void)
{
  unsigned cpu = port_cpu_id ();
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    if (s_procs[i].active && s_procs[i].target_cpu == cpu)
      return &s_procs[i];
  return nullptr;
}

/* -------------------------------------------------------------------------
 * Syscall table exposed to dynamically loaded PIC userland apps (unix_abi.h)
 * ------------------------------------------------------------------------- */

static void
sys_puts (const char* s)
{
  aprintf ("%s", s ? s : "");
}

static void
sys_put_hex (const char* p, uint32_t v)
{
  aprintf ("%s0x%08lx\n", p ? p : "", static_cast<unsigned long> (v));
}

static void
sys_put_dec (const char* p, uint32_t v)
{
  aprintf ("%s%lu\n", p ? p : "", static_cast<unsigned long> (v));
}

static void*
sys_mmap (void* addr, size_t len, uint32_t prot, uint32_t flags)
{
  return tlb_mmap (addr, len, prot, flags, nullptr, 0u);
}

static int
sys_munmap (void* addr, size_t len)
{
  return tlb_munmap (addr, len);
}

static int
sys_mprotect (void* addr, size_t len, uint32_t prot)
{
  return tlb_mprotect (addr, len, prot);
}

static void*
sys_vmalloc (size_t bytes)
{
  return tlb_vmalloc (bytes);
}

static void
sys_vfree (void* ptr)
{
  tlb_vfree (ptr);
}

static uint32_t
sys_getpid (void)
{
  proc_slot_t* p = current_proc ();
  return p ? p->pid : 0u;
}

static uint32_t
sys_getcpu (void)
{
  return port_cpu_id ();
}

static uint32_t
sys_getasid (void)
{
  tlb_space_t* sp = tlb_current_space ();
  return sp ? sp->asid : 0u;
}

static uint32_t
sys_cycles (void)
{
  return app_cycles ();
}

static int
sys_write_file (const char* name, const void* data, uint32_t len)
{
  return fat32_write_file (&g_fs, name, data, len);
}

static int
sys_read_file (const char* name, void* dst, uint32_t max_len, uint32_t* out_len)
{
  return fat32_read_file (&g_fs, name, dst, max_len, out_len);
}

static void
sys_yield (void)
{
  this_thread::yield ();
}

static const unix_api_t g_unix_api = {
  sys_puts,    sys_put_hex, sys_put_dec,    sys_mmap,      sys_munmap,
  sys_mprotect, sys_vmalloc, sys_vfree,      sys_getpid,    sys_getcpu,
  sys_getasid, sys_cycles,  sys_write_file, sys_read_file, sys_yield
};

/* -------------------------------------------------------------------------
 * Process thread trampoline & spawn/wait helpers
 * ------------------------------------------------------------------------- */

static bool g_core1_mpu_ready = false;

static void*
proc_trampoline (void* arg)
{
  proc_slot_t* p = static_cast<proc_slot_t*> (arg);

  /* Wait until kernel has applied cpu_affinity() and bound private ASID space. */
  while (!p->ready || port_cpu_id () != p->target_cpu)
    this_thread::yield ();

  if (p->target_cpu == 1u && !g_core1_mpu_ready)
    {
      tlb_uos_smp_core1_init ();
      g_core1_mpu_ready = true;
    }

  /* Synchronize instruction stream before jumping into dynamically loaded SRAM code! */
  __asm__ volatile ("dsb sy\n\tisb" ::: "memory");

  uintptr_t     entry_addr = reinterpret_cast<uintptr_t> (p->code) + p->entry_off;
  upic_entry_fn entry      = reinterpret_cast<upic_entry_fn> (entry_addr | 1u);

  int rc       = entry (&g_unix_api, p->arg);
  p->exit_code = rc;
  __asm__ volatile ("dmb" ::: "memory");
  p->done = true;
  return nullptr;
}

static int
proc_spawn (unsigned slot, unsigned cpu, const char* filename, uint32_t arg)
{
  if (slot >= kMaxProcs || s_procs[slot].active)
    return -1;

  proc_slot_t* p = &s_procs[slot];
  std::memset (p->code, 0, sizeof (p->code));

  uint32_t flen = 0u;
  if (fat32_read_file (&g_fs, filename, p->code, sizeof (p->code), &flen) != 0
      || flen < sizeof (upic_header_t))
    {
      aprintf ("exec: cannot read '%s' from FAT32\n", filename);
      return -2;
    }

  const upic_header_t* hdr = reinterpret_cast<const upic_header_t*> (p->code);
  if (hdr->magic != UPIC_MAGIC || hdr->entry_offset >= flen)
    {
      aprintf ("exec: '%s' invalid UPIC header (magic=0x%08lx)\n", filename,
               static_cast<unsigned long> (hdr->magic));
      return -3;
    }

  std::snprintf (p->name, sizeof (p->name), "%s", filename);
  p->pid        = s_next_pid++;
  p->arg        = arg;
  p->target_cpu = cpu & 1u;
  p->code_len   = flen;
  p->entry_off  = hdr->entry_offset;
  p->ready      = false;
  p->done       = false;
  p->exit_code  = -999;
  p->active     = true;

  if (tlb_space_init (&p->space, p->name) != TLB_OK)
    {
      p->active = false;
      return -4;
    }

  thread::attributes attr = thread::initializer;
  attr.th_stack_address    = p->stack;
  attr.th_stack_size_bytes = sizeof (p->stack);
  p->th                    = new thread (p->name, proc_trampoline, p, attr);
  tlb_uos_bind_thread (p->th, &p->space);
  p->th->cpu_affinity (1u << p->target_cpu);
  __asm__ volatile ("dmb" ::: "memory");
  p->ready = true;
  return 0;
}

static int
proc_wait (unsigned slot)
{
  proc_slot_t* p = &s_procs[slot];
  while (!p->done)
    {
      tlb_uos_flush_core1_fault ();
      sysclock.sleep_for (10);
    }
  sysclock.sleep_for (10);
  tlb_uos_flush_core1_fault ();

  int rc = p->exit_code;
  tlb_uos_unbind_thread (p->th);
  tlb_space_destroy (&p->space);
  delete p->th;
  p->th     = nullptr;
  p->active = false;
  return rc;
}

/* -------------------------------------------------------------------------
 * Shell commands
 * ------------------------------------------------------------------------- */

static void
ls_cb (const fat32_dirent_info_t* e, void*)
{
  aprintf ("  %-12s %8lu B  (clus %lu)\n", e->name,
           static_cast<unsigned long> (e->size),
           static_cast<unsigned long> (e->first_clus));
}

static void
cmd_free (void)
{
  tlb_stats_t    st;
  tlb_sd_stats_t sds;
  tlb_stats_get (&st);
  tlb_sd_stats_get (&sds);
  uint32_t total_f = FRAMES_KB >> 2;
  uint32_t used_f  = total_f - st.free_frames;

  aprintf ("  Memory       Total        Used        Free\n");
  aprintf ("  SRAM Pool  : %4lu KB    %4lu KB    %4lu KB  (%lu/%lu frames)\n",
           static_cast<unsigned long> (FRAMES_KB),
           static_cast<unsigned long> (used_f * 4u),
           static_cast<unsigned long> (st.free_frames * 4u),
           static_cast<unsigned long> (st.free_frames),
           static_cast<unsigned long> (total_f));
  aprintf ("  VRAM Win   :  256 MB   %4lu L2     256 MB  (2-level L1->PSRAM L2)\n",
           static_cast<unsigned long> (st.l2_in_use));
  aprintf ("  SD Swap    : %4lu MiB  %4lu KB   %4lu MiB  (SD %lu rd / %lu wr, %lu err)\n",
           static_cast<unsigned long> (st.max_swap_slots >> 8),
           static_cast<unsigned long> (st.used_swap_slots * 4u),
           static_cast<unsigned long> ((st.max_swap_slots - st.used_swap_slots) >> 8),
           static_cast<unsigned long> (sds.read_pages),
           static_cast<unsigned long> (sds.write_pages),
           static_cast<unsigned long> (sds.errors));
  aprintf ("  Soft-TLB   : hits=%lu misses=%lu shootdowns=%lu swaps(out=%lu in=%lu)\n",
           static_cast<unsigned long> (st.tlb_hits),
           static_cast<unsigned long> (st.tlb_misses),
           static_cast<unsigned long> (st.tlb_shootdowns),
           static_cast<unsigned long> (st.swap_outs),
           static_cast<unsigned long> (st.swap_ins));
}

static void
cmd_ps (void)
{
  aprintf ("  PID  CPU  ASID  STATE   CMD\n");
  aprintf ("    0    0     0  RUN     kernel/shell\n");
  for (unsigned i = 0u; i < kMaxProcs; ++i)
    if (s_procs[i].active)
      aprintf ("  %3lu    %u  %4u  %-6s  %s\n",
               static_cast<unsigned long> (s_procs[i].pid),
               s_procs[i].target_cpu,
               static_cast<unsigned> (s_procs[i].space.asid),
               s_procs[i].done ? "ZOMBIE" : "RUN", s_procs[i].name);
}

/* -------------------------------------------------------------------------
 * UART0 raw helpers & CRC32-verified host<->RP2350 file transfer (rx / tx)
 * ------------------------------------------------------------------------- */

static uint8_t s_xfer_buf[16384];

static char
uart0_getc (void)
{
  constexpr uint32_t kUart0Dr = 0x40070000u;
  constexpr uint32_t kUart0Fr = 0x40070018u;
  constexpr uint32_t kFrRxfe  = 1u << 4;
  while (rp2350::reg (kUart0Fr) & kFrRxfe)
    this_thread::yield ();
  return static_cast<char> (rp2350::reg (kUart0Dr) & 0xFFu);
}

static uint32_t
crc32_ieee (const uint8_t* data, uint32_t len)
{
  uint32_t c = 0xFFFFFFFFu;
  for (uint32_t i = 0u; i < len; ++i)
    {
      c ^= data[i];
      for (int b = 0; b < 8; ++b)
        c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
    }
  return ~c;
}

static int
hex_nibble (char ch)
{
  if (ch >= '0' && ch <= '9')
    return ch - '0';
  if (ch >= 'a' && ch <= 'f')
    return 10 + (ch - 'a');
  if (ch >= 'A' && ch <= 'F')
    return 10 + (ch - 'A');
  return -1;
}

static bool
parse_hex_u32 (const char* s, uint32_t* out)
{
  uint32_t v = 0u;
  int      n = 0;
  while (*s)
    {
      int d = hex_nibble (*s++);
      if (d < 0)
        return false;
      v = (v << 4) | static_cast<uint32_t> (d);
      n++;
    }
  if (n == 0 || n > 8)
    return false;
  *out = v;
  return true;
}

static unsigned
uart0_read_raw_line (char* out, unsigned max_len)
{
  unsigned pos = 0u;
  for (;;)
    {
      char c = uart0_getc ();
      if (c == '\r' || c == '\n')
        {
          if (pos == 0u)
            continue;
          out[pos] = '\0';
          return pos;
        }
      if (pos + 1u < max_len)
        out[pos++] = c;
    }
}

static int
cmd_rx (const char* fname, uint32_t expected_size)
{
  if (expected_size == 0u || expected_size > sizeof (s_xfer_buf))
    {
      aprintf ("RX_ERR bad size %lu (max %u)\n",
               static_cast<unsigned long> (expected_size),
               static_cast<unsigned> (sizeof (s_xfer_buf)));
      return -1;
    }

  aprintf ("RX_READY %lu\n", static_cast<unsigned long> (expected_size));

  char     line[200];
  uint8_t  chunk[64];
  uint32_t got = 0u;

  for (;;)
    {
      (void)uart0_read_raw_line (line, sizeof (line));
      if (line[0] == 'A')
        {
          aprintf ("RX_ABORT\n");
          return -1;
        }
      if (line[0] == 'D' && line[1] == ' ')
        {
          char* hex_str = line + 2;
          char* sp      = std::strchr (hex_str, ' ');
          if (!sp)
            {
              aprintf ("NAK\n");
              continue;
            }
          *sp++         = '\0';
          uint32_t hlen = static_cast<uint32_t> (std::strlen (hex_str));
          uint32_t crc_rx = 0u;
          if ((hlen & 1u) != 0u || (hlen >> 1) > sizeof (chunk)
              || !parse_hex_u32 (sp, &crc_rx))
            {
              aprintf ("NAK\n");
              continue;
            }
          uint32_t clen = hlen >> 1;
          bool     ok   = true;
          for (uint32_t i = 0u; i < clen; ++i)
            {
              int hi = hex_nibble (hex_str[2u * i]);
              int lo = hex_nibble (hex_str[2u * i + 1u]);
              if (hi < 0 || lo < 0)
                {
                  ok = false;
                  break;
                }
              chunk[i] = static_cast<uint8_t> ((hi << 4) | lo);
            }
          if (!ok || crc32_ieee (chunk, clen) != crc_rx
              || got + clen > expected_size)
            {
              aprintf ("NAK\n");
              continue;
            }
          std::memcpy (s_xfer_buf + got, chunk, clen);
          got += clen;
          aprintf ("OK\n");
          continue;
        }
      if (line[0] == 'E' && line[1] == ' ')
        {
          uint32_t full_crc = 0u;
          if (!parse_hex_u32 (line + 2, &full_crc) || got != expected_size)
            {
              aprintf ("RX_ERR size mismatch %lu/%lu\n",
                       static_cast<unsigned long> (got),
                       static_cast<unsigned long> (expected_size));
              return -2;
            }
          uint32_t calc = crc32_ieee (s_xfer_buf, got);
          if (calc != full_crc)
            {
              aprintf ("RX_ERR crc mismatch 0x%08lx != 0x%08lx\n",
                       static_cast<unsigned long> (calc),
                       static_cast<unsigned long> (full_crc));
              return -3;
            }
          int wr = fat32_write_file (&g_fs, fname, s_xfer_buf, got);
          if (wr != 0)
            {
              aprintf ("RX_ERR fat32 write failed (%d)\n", wr);
              return -4;
            }
          aprintf ("RX_OK %s %lu 0x%08lx\n", fname,
                   static_cast<unsigned long> (got),
                   static_cast<unsigned long> (calc));
          return 0;
        }
      aprintf ("NAK\n");
    }
}

static int
cmd_tx (const char* fname)
{
  uint32_t flen = 0u;
  if (fat32_read_file (&g_fs, fname, s_xfer_buf, sizeof (s_xfer_buf), &flen)
      != 0)
    {
      aprintf ("TX_ERR cannot open '%s'\n", fname);
      return -1;
    }
  uint32_t full_crc = crc32_ieee (s_xfer_buf, flen);
  aprintf ("TX_BEGIN %lu %08lx\n", static_cast<unsigned long> (flen),
           static_cast<unsigned long> (full_crc));

  static const char kHex[] = "0123456789abcdef";
  char              hbuf[129];
  uint32_t          off = 0u;
  while (off < flen)
    {
      uint32_t clen = flen - off;
      if (clen > 64u)
        clen = 64u;
      for (uint32_t i = 0u; i < clen; ++i)
        {
          uint8_t b         = s_xfer_buf[off + i];
          hbuf[2u * i]      = kHex[b >> 4];
          hbuf[2u * i + 1u] = kHex[b & 0x0Fu];
        }
      hbuf[2u * clen] = '\0';
      uint32_t ccrc   = crc32_ieee (s_xfer_buf + off, clen);
      aprintf ("D %s %08lx\n", hbuf, static_cast<unsigned long> (ccrc));
      off += clen;
    }
  aprintf ("TX_END\n");
  return 0;
}

static int
run_shell_cmd (const char* line, bool echo_prompt = true)
{
  if (echo_prompt)
    aprintf ("rp2350:/# %s\n", line);

  char buf[128];
  std::snprintf (buf, sizeof (buf), "%s", line);

  char* argv[6];
  int   argc = 0;
  char* tok  = std::strtok (buf, " \t\r\n");
  while (tok && argc < 6)
    {
      argv[argc++] = tok;
      tok          = std::strtok (nullptr, " \t\r\n");
    }
  if (argc == 0)
    return 0;

  if (std::strcmp (argv[0], "help") == 0)
    {
      aprintf ("  Commands: uname, ls, cat <f>, write <f> <txt>, rm <f>, echo <txt>,\n"
               "            rx <f> <sz>, tx <f>, free, ps, exec <bin>,\n"
               "            spawn <bin0> <bin1>, vtest, exit\n");
      return 0;
    }
  if (std::strcmp (argv[0], "echo") == 0)
    {
      const char* text = (argc >= 2) ? std::strstr (line, argv[1]) : "";
      aprintf ("  %s\n", text ? text : "");
      return 0;
    }
  if (std::strcmp (argv[0], "uname") == 0)
    {
      aprintf ("  RP2350-UnixLite 0.1.0 cortex-m33 2-core SMP %uMHz "
               "(µOS++ IIIe + libtlb_smmu.a + FAT32)\n",
               static_cast<unsigned> (app_cpu_hz () / 1000000u));
      return 0;
    }
  if (std::strcmp (argv[0], "ls") == 0)
    {
      int n = fat32_list_root (&g_fs, ls_cb, nullptr);
      aprintf ("  (%d entries on %lu MiB FAT32 Partition 1)\n", n,
               static_cast<unsigned long> (g_fs.part_sectors / 2048u));
      return (n >= 0) ? 0 : -1;
    }
  if (std::strcmp (argv[0], "cat") == 0 && argc >= 2)
    {
      char     tmp[256];
      uint32_t got = 0u;
      if (fat32_read_file (&g_fs, argv[1], tmp, sizeof (tmp) - 1u, &got) != 0)
        {
          aprintf ("  cat: cannot open '%s'\n", argv[1]);
          return -1;
        }
      tmp[got] = '\0';
      aprintf ("  %s", tmp);
      if (got == 0u || tmp[got - 1u] != '\n')
        aprintf ("\n");
      return 0;
    }
  if (std::strcmp (argv[0], "write") == 0 && argc >= 3)
    {
      const char* text = std::strstr (line, argv[2]);
      if (!text)
        text = argv[2];
      int r = fat32_write_file (&g_fs, argv[1], text,
                                static_cast<uint32_t> (std::strlen (text)));
      if (r == 0)
        aprintf ("  wrote %u bytes to /%s\n",
                 static_cast<unsigned> (std::strlen (text)), argv[1]);
      return r;
    }
  if (std::strcmp (argv[0], "rm") == 0 && argc >= 2)
    {
      int r = fat32_remove_file (&g_fs, argv[1]);
      if (r == 0)
        aprintf ("  removed /%s\n", argv[1]);
      return r;
    }
  if (std::strcmp (argv[0], "free") == 0)
    {
      cmd_free ();
      return 0;
    }
  if (std::strcmp (argv[0], "ps") == 0)
    {
      cmd_ps ();
      return 0;
    }
  if (std::strcmp (argv[0], "exec") == 0 && argc >= 2)
    {
      uint32_t t0 = app_cycles ();
      if (proc_spawn (0u, 1u, argv[1], 0x42u) != 0)
        return -1;
      uint32_t pid  = s_procs[0].pid;
      uint16_t asid = s_procs[0].space.asid;
      int      rc   = proc_wait (0u);
      uint32_t ms   = static_cast<uint32_t> (
          (static_cast<uint64_t> (app_cycles () - t0) * 1000ull) / app_cpu_hz ());
      aprintf ("  [pid=%lu cpu=1 asid=%u] '%s' exited with 0x%x in %lu ms\n",
               static_cast<unsigned long> (pid), static_cast<unsigned> (asid),
               argv[1], static_cast<unsigned> (rc),
               static_cast<unsigned long> (ms));
      return (rc >= 0) ? 0 : -1;
    }
  if (std::strcmp (argv[0], "spawn") == 0 && argc >= 3)
    {
      /* Launch TWO isolated PIC processes concurrently on Core 0 & Core 1! */
      uint32_t t0 = app_cycles ();
      if (proc_spawn (0u, 0u, argv[1], 0x101u) != 0)
        return -1;
      if (proc_spawn (1u, 1u, argv[2], 0x202u) != 0)
        {
          (void)proc_wait (0u);
          return -1;
        }
      cmd_ps ();
      uint32_t p0 = s_procs[0].pid, p1 = s_procs[1].pid;
      uint16_t a0 = s_procs[0].space.asid, a1 = s_procs[1].space.asid;
      int      r0 = proc_wait (0u);
      int      r1 = proc_wait (1u);
      uint32_t ms = static_cast<uint32_t> (
          (static_cast<uint64_t> (app_cycles () - t0) * 1000ull) / app_cpu_hz ());
      aprintf ("  dual-core spawn finished in %lu ms:\n"
               "    core0 [pid=%lu asid=%u] %-10s -> exit 0x%x\n"
               "    core1 [pid=%lu asid=%u] %-10s -> exit 0x%x\n",
               static_cast<unsigned long> (ms), static_cast<unsigned long> (p0),
               static_cast<unsigned> (a0), argv[1], static_cast<unsigned> (r0),
               static_cast<unsigned long> (p1), static_cast<unsigned> (a1),
               argv[2], static_cast<unsigned> (r1));
      return (r0 >= 0 && r1 >= 0) ? 0 : -1;
    }
  if (std::strcmp (argv[0], "rx") == 0 && argc >= 3)
    {
      uint32_t sz = static_cast<uint32_t> (std::strtoul (argv[2], nullptr, 10));
      return cmd_rx (argv[1], sz);
    }
  if (std::strcmp (argv[0], "tx") == 0 && argc >= 2)
    {
      return cmd_tx (argv[1]);
    }
  if (std::strcmp (argv[0], "vtest") == 0)
    {
      /* Test 16 MiB C++ new[]/delete[] + 16 MiB linker .vram_bss! */
      constexpr size_t kN = 4u << 20; /* 16 MiB floats */
      float*           a  = new float[kN];
      if (!a)
        return -1;
      a[0]      = 1.25f;
      a[kN - 1] = 99.5f;
      bool ok   = (a[0] == 1.25f && a[kN - 1] == 99.5f);
      delete[] a;

      g_kbuf_vram[0]            = 0x55AA1234u;
      g_kbuf_vram[(4u << 20) - 1] = 0xAA554321u;
      ok = ok && (g_kbuf_vram[0] == 0x55AA1234u)
           && (g_kbuf_vram[(4u << 20) - 1] == 0xAA554321u);
      tlb_madvise (g_kbuf_vram, sizeof (g_kbuf_vram), TLB_MADV_DONTNEED);
      aprintf ("  vtest: 16 MiB new float[4M]/delete[] + 16 MiB .vram_bss: %s\n",
               ok ? "OK" : "FAIL");
      return ok ? 0 : -1;
    }

  aprintf ("  unknown command '%s' (try 'help')\n", argv[0]);
  return -1;
}

#if INTERACTIVE_SHELL
/* Interactive UART0 PL011 shell with full VT100 arrow-key line editor &
 * 16-entry command history (Up/Down/Left/Right, Home/End, Backspace, Delete,
 * Ctrl-A/E/C/L). */
static void
redraw_line (const char* line, unsigned len, unsigned cursor)
{
  aprintf ("\r\x1b[Krp2350:/# ");
  for (unsigned i = 0u; i < len; ++i)
    aprintf ("%c", line[i]);
  if (cursor < len)
    aprintf ("\x1b[%uD", len - cursor);
}

static void
interactive_uart_loop (void)
{
  constexpr uint32_t kUart0Dr  = 0x40070000u;
  constexpr uint32_t kUart0Fr  = 0x40070018u;
  constexpr uint32_t kFrRxfe   = 1u << 4;
  constexpr unsigned kHistMax  = 16u;
  constexpr unsigned kLineMax  = 118u;

  static char hist[kHistMax][kLineMax + 1u];
  unsigned    hist_count = 0u;

  /* Drain any stale boot garbage from RX FIFO. */
  while ((rp2350::reg (kUart0Fr) & kFrRxfe) == 0u)
    {
      uint32_t sink = rp2350::reg (kUart0Dr);
      (void)sink;
    }

  aprintf ("\nInteractive shell ready on UART0 (115200 8N1). Type 'help'.\n");
  char line[kLineMax + 1u];

  for (;;)
    {
      unsigned len      = 0u;
      unsigned cursor   = 0u;
      int      hist_pos = static_cast<int> (hist_count);
      line[0]           = '\0';
      aprintf ("rp2350:/# ");

      for (;;)
        {
          char c = uart0_getc ();

          if (c == '\r' || c == '\n')
            {
              aprintf ("\n");
              line[len] = '\0';
              break;
            }
          if (c == 0x03) /* Ctrl-C: cancel line */
            {
              aprintf ("^C\n");
              len       = 0u;
              cursor    = 0u;
              line[0]   = '\0';
              break;
            }
          if (c == 0x0C) /* Ctrl-L: clear screen & redraw */
            {
              aprintf ("\x1b[2J\x1b[H");
              redraw_line (line, len, cursor);
              continue;
            }
          if (c == 0x01) /* Ctrl-A: Home */
            {
              if (cursor > 0u)
                {
                  aprintf ("\x1b[%uD", cursor);
                  cursor = 0u;
                }
              continue;
            }
          if (c == 0x05) /* Ctrl-E: End */
            {
              if (cursor < len)
                {
                  aprintf ("\x1b[%uC", len - cursor);
                  cursor = len;
                }
              continue;
            }
          if (c == 0x08 || c == 0x7F) /* Backspace */
            {
              if (cursor > 0u)
                {
                  std::memmove (&line[cursor - 1u], &line[cursor],
                                len - cursor);
                  cursor--;
                  len--;
                  line[len] = '\0';
                  redraw_line (line, len, cursor);
                }
              continue;
            }
          if (c == 0x1B) /* ANSI / VT100 escape sequence */
            {
              char c1 = uart0_getc ();
              if (c1 == '[' || c1 == 'O')
                {
                  char c2 = uart0_getc ();
                  if (c2 == 'D') /* Left arrow */
                    {
                      if (cursor > 0u)
                        {
                          cursor--;
                          aprintf ("\x1b[D");
                        }
                    }
                  else if (c2 == 'C') /* Right arrow */
                    {
                      if (cursor < len)
                        {
                          cursor++;
                          aprintf ("\x1b[C");
                        }
                    }
                  else if (c2 == 'A') /* Up arrow: older history */
                    {
                      int min_h = (hist_count > kHistMax)
                                      ? static_cast<int> (hist_count - kHistMax)
                                      : 0;
                      if (hist_count > 0u && hist_pos > min_h)
                        {
                          hist_pos--;
                          unsigned idx = static_cast<unsigned> (hist_pos)
                                         % kHistMax;
                          std::snprintf (line, sizeof (line), "%s", hist[idx]);
                          len    = static_cast<unsigned> (std::strlen (line));
                          cursor = len;
                          redraw_line (line, len, cursor);
                        }
                    }
                  else if (c2 == 'B') /* Down arrow: newer history */
                    {
                      if (hist_pos < static_cast<int> (hist_count))
                        {
                          hist_pos++;
                          if (hist_pos == static_cast<int> (hist_count))
                            {
                              line[0] = '\0';
                              len     = 0u;
                            }
                          else
                            {
                              unsigned idx = static_cast<unsigned> (hist_pos)
                                             % kHistMax;
                              std::snprintf (line, sizeof (line), "%s",
                                             hist[idx]);
                              len = static_cast<unsigned> (std::strlen (line));
                            }
                          cursor = len;
                          redraw_line (line, len, cursor);
                        }
                    }
                  else if (c2 == 'H') /* Home */
                    {
                      if (cursor > 0u)
                        {
                          aprintf ("\x1b[%uD", cursor);
                          cursor = 0u;
                        }
                    }
                  else if (c2 == 'F') /* End */
                    {
                      if (cursor < len)
                        {
                          aprintf ("\x1b[%uC", len - cursor);
                          cursor = len;
                        }
                    }
                  else if (c2 == '3') /* Delete: ESC [ 3 ~ */
                    {
                      char c3 = uart0_getc ();
                      if (c3 == '~' && cursor < len)
                        {
                          std::memmove (&line[cursor], &line[cursor + 1u],
                                        len - cursor - 1u);
                          len--;
                          line[len] = '\0';
                          redraw_line (line, len, cursor);
                        }
                    }
                  else if (c2 == '1' || c2 == '4') /* Home/End: ESC [ 1/4 ~ */
                    {
                      (void)uart0_getc ();
                      if (c2 == '1' && cursor > 0u)
                        {
                          aprintf ("\x1b[%uD", cursor);
                          cursor = 0u;
                        }
                      else if (c2 == '4' && cursor < len)
                        {
                          aprintf ("\x1b[%uC", len - cursor);
                          cursor = len;
                        }
                    }
                }
              continue;
            }
          if (c >= 0x20 && c < 0x7F && len < kLineMax)
            {
              if (cursor == len)
                {
                  line[len++] = c;
                  cursor      = len;
                  line[len]   = '\0';
                  aprintf ("%c", c);
                }
              else
                {
                  std::memmove (&line[cursor + 1u], &line[cursor],
                                len - cursor);
                  line[cursor++] = c;
                  len++;
                  line[len] = '\0';
                  redraw_line (line, len, cursor);
                }
            }
        }

      if (len > 0u)
        {
          if (std::strcmp (line, "exit") == 0 || std::strcmp (line, "quit") == 0)
            {
              aprintf ("  bye! (shell exiting)\n");
              for (;;)
                {
                  char c = uart0_getc ();
                  if (c == '\r' || c == '\n')
                    break;
                }
              continue;
            }
          /* Save non-duplicate command in history ring buffer. */
          bool dup = (hist_count > 0u)
                     && (std::strcmp (hist[(hist_count - 1u) % kHistMax], line)
                         == 0);
          if (!dup)
            {
              std::snprintf (hist[hist_count % kHistMax], kLineMax + 1u, "%s",
                             line);
              hist_count++;
            }
          (void)run_shell_cmd (line, false);
        }
    }
}
#endif

/* -------------------------------------------------------------------------
 * os_main
 * ------------------------------------------------------------------------- */

int
os_main (int argc, char* argv[])
{
  (void)argc;
  (void)argv;
#if INTERACTIVE_SHELL
  tlb_uos_set_semihosting (false);
#endif

  aprintf ("\n================================================================\n");
  aprintf ("  RP2350-UnixLite: Native 250 MHz Dual-Core POSIX/Unix-Lite OS\n");
  aprintf ("  µOS++ IIIe SMP + libtlb_smmu.a + FAT32 + PIC Dynamic Loader\n");
  aprintf ("================================================================\n");

  tlb_uos_smp_launch_core1 ();

  tlb_uos_cfg_t cfg;
  std::memset (&cfg, 0, sizeof (cfg));
  cfg.frames                = s_frames;
  cfg.nframes               = FRAMES_KB >> 2;
  cfg.swap_kind             = TLB_SWAP_SDCARD;
  cfg.clean_sd_swap         = true;  /* always clean microSD swap at boot! */
  cfg.malloc_vram_threshold = 8192u; /* malloc/new >= 8 KB -> 256 MB VRAM */

  tlb_sd_info_t sd;
  int           rc = tlb_uos_smp_init (&cfg, &sd);
  check (rc == TLB_OK, "tlb_uos_smp_init (256 MB VRAM + 1 GB SD swap cleaned)");
  if (rc != TLB_OK)
    {
      aprintf ("FATAL: tlb_uos_smp_init failed (%d)\nRESULT: FAIL\n", rc);
      app_exit (1);
    }

  rc = fat32_mount (&g_fs);
  check (rc == 0, "mount FAT32 Partition 1");
  if (rc != 0)
    {
      aprintf ("FATAL: fat32_mount failed (%d)\nRESULT: FAIL\n", rc);
      app_exit (1);
    }
  aprintf ("Mounted / (FAT32 Part 1, %lu MiB, %lu sec/clus) + swap (Part 2, %lu MiB)\n",
           static_cast<unsigned long> (g_fs.part_sectors / 2048u),
           static_cast<unsigned long> (g_fs.secs_per_clus),
           static_cast<unsigned long> (sd.swap_bytes >> 20));

  /* Install factory PIC apps & README onto real FAT32 Partition 1. */
  const char* readme
      = "RP2350-UnixLite on Waveshare RP2350-PiZero (2x Cortex-M33 SMP + libtlb_smmu.a)\n";
  check (fat32_write_file (&g_fs, "README.TXT", readme,
                           static_cast<uint32_t> (std::strlen (readme)))
             == 0,
         "install /README.TXT onto FAT32");
  check (fat32_write_file (&g_fs, "HELLO.BIN", g_seed_hello_bin,
                           sizeof (g_seed_hello_bin))
             == 0,
         "install /HELLO.BIN PIC app onto FAT32");
  check (fat32_write_file (&g_fs, "VMEM.BIN", g_seed_vmem_bin,
                           sizeof (g_seed_vmem_bin))
             == 0,
         "install /VMEM.BIN PIC app onto FAT32");
  aprintf ("Installed PIC userland apps on FAT32: /HELLO.BIN (%u B), /VMEM.BIN (%u B)\n\n",
           static_cast<unsigned> (sizeof (g_seed_hello_bin)),
           static_cast<unsigned> (sizeof (g_seed_vmem_bin)));

  /* Run automated Unix-Lite OS verification session. */
  check (run_shell_cmd ("uname") == 0, "cmd: uname");
  check (run_shell_cmd ("ls") == 0, "cmd: ls");
  check (run_shell_cmd ("cat README.TXT") == 0, "cmd: cat README.TXT");
  check (run_shell_cmd ("write NOTE.TXT Hello_from_RP2350_FAT32!") == 0,
         "cmd: write NOTE.TXT");
  check (run_shell_cmd ("cat NOTE.TXT") == 0, "cmd: cat NOTE.TXT");
  check (run_shell_cmd ("rm NOTE.TXT") == 0, "cmd: rm NOTE.TXT");
  check (run_shell_cmd ("exec HELLO.BIN") == 0,
         "cmd: exec /HELLO.BIN (dynamic PIC load on Core 1, private ASID)");
  check (run_shell_cmd ("cat HELLO.LOG") == 0,
         "cmd: cat /HELLO.LOG (written by userland PIC app!)");
  check (run_shell_cmd ("spawn HELLO.BIN VMEM.BIN") == 0,
         "cmd: dual-core concurrent PIC spawn (Core 0 + Core 1, separate ASIDs @ 0x60000000 + SD swap)");
  check (run_shell_cmd ("vtest") == 0,
         "cmd: vtest (16 MiB C++ new[]/delete[] + 16 MiB .vram_bss)");
  check (run_shell_cmd ("free") == 0, "cmd: free");

  tlb_stats_t    st;
  tlb_sd_stats_t sds;
  tlb_stats_get (&st);
  tlb_sd_stats_get (&sds);
  check (sds.errors == 0u, "zero microSD I/O errors across FAT32 + swap");
  check (st.free_frames == (FRAMES_KB >> 2), "zero leaked SRAM frames");
  check (st.swap_outs > 0u && st.swap_ins > 0u,
         "live dual-core microSD swap exercised alongside FAT32");

  aprintf ("\nTotals: checks %d pass / %d fail | SD %lu rd / %lu wr (%lu err) | frames %lu/%lu free\n",
           s_pass, s_fail, static_cast<unsigned long> (sds.read_pages),
           static_cast<unsigned long> (sds.write_pages),
           static_cast<unsigned long> (sds.errors),
           static_cast<unsigned long> (st.free_frames),
           static_cast<unsigned long> (FRAMES_KB >> 2));
  aprintf ("RESULT: %s\n", (s_fail == 0) ? "PASS" : "FAIL");

#if INTERACTIVE_SHELL
  interactive_uart_loop ();
#else
  app_exit (s_fail == 0 ? 0 : 1);
#endif
  return 0;
}
