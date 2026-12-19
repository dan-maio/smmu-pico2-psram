/*
 * unix_host.h - host-Linux compatibility shim for UnixMixt .ELF apps.
 *
 * Apps include this file only under `#ifdef __linux__`; on the RP2350 they
 * include libunix's `unix.h` as before.  The shim maps the small libunix
 * surface (threads, shared memory, VRAM block copies, flat files, flash
 * data files and stop requests) onto ordinary POSIX/Linux facilities so
 * every app can be built and exercised on a Linux host.
 *
 * This is a test/development aid, not an emulator: UnixLite address
 * windows are ordinary process mappings, sys_getasid() returns 1, and
 * power-loss / swap / guest-RPC behavior is not modelled.
 */

#ifndef RP2350_UNIX_HOST_H_
#define RP2350_UNIX_HOST_H_

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS 0x20
#endif
#ifndef MAP_ANON
#define MAP_ANON MAP_ANONYMOUS
#endif
#ifndef EOF
#define EOF (-1)
#endif

/* App metadata macros from unix.h (ignored on the host). */
#define UNIX_APP_NEEDS(...)
#define UNIX_CODE_IN_SRAM 1u

/* SHM flags from unix_abi.h. */
#ifndef SHM_CREAT
#define SHM_CREAT (1u << 0)
#define SHM_EXCL  (1u << 1)
#define SHM_TRUNC (1u << 2)
#endif

/* Host mmap: accept the UnixLite MAP_FIXED request as a hint instead of
 * failing when the low fixed address is unavailable (common in Linux
 * containers). Apps must use the returned pointer. */
static inline void*
host_mmap (void* addr, size_t len, int prot, int flags, int fd, off_t off)
{
  flags &= ~MAP_FIXED;
  if ((flags & (MAP_PRIVATE | MAP_SHARED)) == 0)
    flags |= MAP_PRIVATE; /* Linux requires MAP_PRIVATE/SHARED with MAP_ANONYMOUS */
  return mmap (addr, len, prot, flags, fd, off);
}
#define mmap host_mmap

/* ---- virtual memory helpers ------------------------------------------- */
static inline void*
sys_vmalloc (size_t bytes)
{
  if (bytes == 0u)
    return NULL;
  return malloc (bytes);
}
static inline void
sys_vfree (void* ptr)
{
  free (ptr);
}

static inline int
sys_vread (const void* va, void* dst, uint32_t len)
{
  if (!dst || (!va && len))
    return -1;
  if (len)
    memcpy (dst, va, len);
  return 0;
}
static inline int
sys_vwrite (void* va, const void* src, uint32_t len)
{
  if (!va || (!src && len))
    return -1;
  if (len)
    memcpy (va, src, len);
  return 0;
}
static inline uint32_t
sys_atomic_add (volatile uint32_t* addr, uint32_t delta)
{
  return __atomic_fetch_add ((uint32_t*) (void*) addr, delta,
                             __ATOMIC_SEQ_CST);
}
static inline uint32_t
sys_cycles (void)
{
  struct timespec ts;
  (void)clock_gettime (CLOCK_MONOTONIC, &ts);
  return (uint32_t) ((uint64_t)ts.tv_sec * 1000000u
                     + (uint64_t)ts.tv_nsec / 1000u);
}

/* ---- stop request (SIGINT/SIGTERM set the flag) ----------------------- */
static volatile sig_atomic_t g_host_stop = 0;
static int                   g_host_sig_installed = 0;

static void
host_stop_handler (int sig)
{
  (void)sig;
  g_host_stop = 1;
}

static inline int
sys_should_stop (void)
{
  if (!g_host_sig_installed)
    {
      struct sigaction sa;
      memset (&sa, 0, sizeof sa);
      sa.sa_handler = host_stop_handler;
      sigemptyset (&sa.sa_mask);
      sa.sa_flags = 0;
      (void)sigaction (SIGINT, &sa, NULL);
      (void)sigaction (SIGTERM, &sa, NULL);
      g_host_sig_installed = 1;
    }
  return g_host_stop != 0;
}

static inline uint32_t
sys_getasid (void)
{
  return 1u;
}

/* ---- threads ----------------------------------------------------------- */
#define HOST_MAX_THREADS 8
static struct
{
  pthread_t thread;
  int (*fn) (void*);
  void* arg;
  int   rc;
  int   started;
} g_host_threads[HOST_MAX_THREADS];

static void*
host_thread_entry (void* p)
{
  int i = (int) (intptr_t) p;
  g_host_threads[i].rc = g_host_threads[i].fn (g_host_threads[i].arg);
  return NULL;
}

static inline int
sys_thread_create (int (*fn) (void*), void* arg)
{
  if (!fn)
    return -1;
  for (int i = 0; i < HOST_MAX_THREADS; ++i)
    if (!g_host_threads[i].started)
      {
        g_host_threads[i].fn      = fn;
        g_host_threads[i].arg     = arg;
        g_host_threads[i].rc      = 0;
        g_host_threads[i].started = 1;
        if (pthread_create (&g_host_threads[i].thread, NULL,
                            host_thread_entry, (void*) (intptr_t) i)
            != 0)
          {
            g_host_threads[i].started = 0;
            return -1;
          }
        return i + 1;
      }
  return -1;
}

static inline int
sys_thread_join (int tid)
{
  if (tid <= 0 || tid > HOST_MAX_THREADS)
    return -1;
  int i = tid - 1;
  if (!g_host_threads[i].started)
    return -1;
  (void)pthread_join (g_host_threads[i].thread, NULL);
  g_host_threads[i].started = 0;
  return g_host_threads[i].rc;
}

/* Put a real terminal stdin into non-canonical mode so one key ('x')
 * reaches the app immediately without waiting for RETURN; restore it on
 * exit so the invoking shell is left as it was.  Pipes are unaffected. */
static struct termios g_host_stdin_saved;
static int             g_host_stdin_raw = 0;

static inline void
host_stdin_raw (void)
{
  if (!g_host_stdin_raw && isatty (STDIN_FILENO))
    {
      if (tcgetattr (STDIN_FILENO, &g_host_stdin_saved) == 0)
        {
          struct termios t = g_host_stdin_saved;
          t.c_lflag &= ~(tcflag_t)ICANON;
          t.c_cc[VMIN]  = 0;
          t.c_cc[VTIME] = 0;
          if (tcsetattr (STDIN_FILENO, TCSANOW, &t) == 0)
            g_host_stdin_raw = 1;
        }
    }
}

static inline void
host_stdin_restore (void)
{
  if (g_host_stdin_raw)
    {
      (void)tcsetattr (STDIN_FILENO, TCSANOW, &g_host_stdin_saved);
      g_host_stdin_raw = 0;
    }
}

/* Non-blocking keyboard input for the host apps (stdin). */
static inline int
sys_getc_nonblock (void)
{
  fd_set rfds;
  FD_ZERO (&rfds);
  FD_SET (STDIN_FILENO, &rfds);
  struct timeval tv;
  tv.tv_sec  = 0;
  tv.tv_usec = 0;
  if (select (STDIN_FILENO + 1, &rfds, NULL, NULL, &tv) > 0
      && FD_ISSET (STDIN_FILENO, &rfds))
    {
      unsigned char c;
      if (read (STDIN_FILENO, &c, 1u) == 1)
        return (int)c;
    }
  return EOF;
}

/* ---- named shared memory ---------------------------------------------- */
#define HOST_MAX_SHM 16
static struct
{
  char   name[32];
  int    fd;
  void*  ptr;
  size_t size;
  int    used;
} g_host_shm[HOST_MAX_SHM];

static inline void
host_shm_path (const char* name, char* out, size_t cap)
{
  snprintf (out, cap, "/unixmixt_%s", name ? name : "anon");
}

static inline void*
sys_shm_open (const char* name, size_t bytes, uint32_t flags)
{
  if (!name || name[0] == '\0' || bytes == 0u)
    return NULL;
  char path[64];
  host_shm_path (name, path, sizeof path);
  int oflags = O_RDWR;
  if (flags & SHM_CREAT)
    oflags |= O_CREAT;
  if (flags & SHM_EXCL)
    oflags |= O_EXCL;
  if (flags & SHM_TRUNC)
    oflags |= O_TRUNC;
  int fd = shm_open (path, oflags, 0600);
  if (fd < 0)
    return NULL;
  if ((flags & SHM_CREAT) || (flags & SHM_TRUNC))
    {
      if (ftruncate (fd, (off_t) bytes) != 0)
        {
          close (fd);
          return NULL;
        }
    }
  void* p = mmap (NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED)
    {
      close (fd);
      return NULL;
    }
  for (int i = 0; i < HOST_MAX_SHM; ++i)
    if (!g_host_shm[i].used)
      {
        snprintf (g_host_shm[i].name, sizeof g_host_shm[i].name, "%s", name);
        g_host_shm[i].fd    = fd;
        g_host_shm[i].ptr   = p;
        g_host_shm[i].size  = bytes;
        g_host_shm[i].used  = 1;
        return p;
      }
  munmap (p, bytes);
  close (fd);
  return NULL;
}

static inline int
sys_shm_close (const char* name)
{
  if (!name)
    return -1;
  for (int i = 0; i < HOST_MAX_SHM; ++i)
    if (g_host_shm[i].used && strcmp (g_host_shm[i].name, name) == 0)
      {
        munmap (g_host_shm[i].ptr, g_host_shm[i].size);
        close (g_host_shm[i].fd);
        g_host_shm[i].used = 0;
        return 0;
      }
  return -1;
}

static inline int
sys_shm_unlink (const char* name)
{
  if (!name)
    return -1;
  char path[64];
  host_shm_path (name, path, sizeof path);
  return shm_unlink (path);
}

/* ---- flat files ------------------------------------------------------- */
static inline void
host_file_name (const char* name, char* out, size_t cap)
{
  if (!name)
    {
      out[0] = '\0';
      return;
    }
  const size_t n = strlen (name);
  if (n == 11u && strchr (name, '.') == NULL)
    {
      char base[9];
      char ext[4];
      unsigned bn = 0u, en = 0u;
      for (unsigned i = 0u; i < 8u; ++i)
        if (name[i] != ' ')
          base[bn++] = name[i];
      base[bn] = '\0';
      for (unsigned i = 0u; i < 3u; ++i)
        if (name[8u + i] != ' ')
          ext[en++] = name[8u + i];
      ext[en] = '\0';
      if (en)
        snprintf (out, cap, "%s.%s", base, ext);
      else
        snprintf (out, cap, "%s", base);
      return;
    }
  snprintf (out, cap, "%s", name);
}

static inline int
sys_write_file (const char* name, const void* data, uint32_t len)
{
  char path[256];
  host_file_name (name, path, sizeof path);
  FILE* f = fopen (path, "wb");
  if (!f)
    return -1;
  size_t n = len ? fwrite (data, 1u, len, f) : 0u;
  int r = (n == (size_t) len && fclose (f) == 0) ? 0 : -1;
  return r;
}

static inline int
sys_read_file (const char* name, void* dst, uint32_t max_len,
               uint32_t* out_len)
{
  char path[256];
  host_file_name (name, path, sizeof path);
  FILE* f = fopen (path, "rb");
  if (!f)
    return -2;
  size_t n = max_len ? fread (dst, 1u, max_len, f) : 0u;
  fclose (f);
  if (out_len)
    *out_len = (uint32_t) n;
  return 0;
}

/* ---- flash data files (host: ordinary files in the current directory) -- */
static inline int
host_read_whole_file (const char* name, void** out, uint32_t* size)
{
  *out = NULL;
  *size = 0u;
  if (!name)
    return -1;
  FILE* f = fopen (name, "rb");
  if (!f)
    return -1;
  if (fseek (f, 0, SEEK_END) != 0)
    {
      fclose (f);
      return -1;
    }
  long n = ftell (f);
  if (n < 0)
    {
      fclose (f);
      return -1;
    }
  rewind (f);
  void* p = malloc ((size_t) n ? (size_t) n : 1u);
  if (!p)
    {
      fclose (f);
      return -1;
    }
  size_t got = (size_t) n ? fread (p, 1u, (size_t) n, f) : 0u;
  fclose (f);
  if (got != (size_t) n)
    {
      free (p);
      return -1;
    }
  *out = p;
  *size = (uint32_t) n;
  return 0;
}

static inline const void*
sys_flash_map (const char* name, uint32_t* size)
{
  void* p = NULL;
  uint32_t n = 0u;
  if (host_read_whole_file (name, &p, &n) != 0)
    return NULL;
  if (size)
    *size = n;
  return p;
}

static inline void*
sys_flash_mmap (const char* name, uint32_t* size)
{
  void* src = NULL;
  uint32_t n = 0u;
  if (host_read_whole_file (name, &src, &n) != 0)
    return NULL;
  if (n == 0u)
    {
      free (src);
      if (size)
        *size = 0u;
      return NULL;
    }
  void* p = mmap (NULL, n, PROT_READ | PROT_WRITE,
                  MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
  if (p == MAP_FAILED)
    {
      free (src);
      return NULL;
    }
  memcpy (p, src, n);
  free (src);
  if (mprotect (p, n, PROT_READ) != 0)
    {
      munmap (p, n);
      return NULL;
    }
  if (size)
    *size = n;
  return p;
}

static inline void*
sys_flash_mmap_rw (const char* name, uint32_t* size)
{
  void* src = NULL;
  uint32_t n = 0u;
  if (host_read_whole_file (name, &src, &n) != 0)
    return NULL;
  if (n == 0u)
    {
      free (src);
      if (size)
        *size = 0u;
      return NULL;
    }
  void* p = mmap (NULL, n, PROT_READ | PROT_WRITE,
                  MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
  if (p == MAP_FAILED)
    {
      free (src);
      return NULL;
    }
  memcpy (p, src, n);
  free (src);
  if (size)
    *size = n;
  return p;
}

#endif /* RP2350_UNIX_HOST_H_ */
