/*
 * sys.c - what newlib-nano needs from the OS, for libc-arm.lib (Makefile).
 *
 * The library is all of newlib-nano's libc, but its allocator: malloc,
 * free, calloc, realloc come from the OS (the process's heap, the same one
 * the app and its other libraries use), so a block may be freed by any of
 * them. Its system calls are here:
 *
 *   fd 0       the app's terminal, cooked: echo, backspace, a line at a time
 *   fd 1, 2    the app's terminal
 *              (or the file or pipe the shell gave: exec a > f, exec a | b)
 *   fd 3...    files of the SD card's root folder and pipes: the OS's
 *              descriptors, 8 per process, these three included
 *   exit       ends the process (atexit functions, destructors, then the
 *              libraries' destructors: what a return from main does)
 *
 * The rest (fork, exec, links, folders, time, signals to others) fail with
 * ENOSYS. This file is built with -mlong-calls: newlib's own code is not,
 * so every call out of the library goes through here (Makefile, "calls").
 */
#ifdef __linux__
/*
 * Host Linux build: this file is the newlib-nano <-> UnixLite syscall
 * shim (newlib's <reent.h>, libunix's __unix_sys).  A Linux host links its
 * own system libc instead; keep an explicit portable marker so the host
 * build still compiles this library source cleanly.
 */
/* No target shim code is compiled for the host. */
#else
#include "unix_abi.h"

#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <reent.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/times.h>
#include <sys/time.h>

/* The library's __unix_sys: the word in the slot's library header. */
extern const unix_api_t* __unix_sys;
#define SYS __unix_sys

/* From the OS (or arm_sup, for a guest): the process's heap, and its end. */
extern void* malloc (size_t n);
extern void  free (void* p);
extern void* calloc (size_t n, size_t sz);
extern void* realloc (void* p, size_t n);
extern void  __unix_exit (int code) __attribute__ ((noreturn));

/* ---- the allocator: on ARM newlib's code calls these (its malloc, free,
 * calloc and realloc are renamed __nl_*, Makefile: its calls are short,
 * these are long); on RISC-V it calls the imports themselves ---- */

#if defined(__arm__)
void* __nl_malloc (size_t n) { return malloc (n); }
void  __nl_free (void* p) { free (p); }
void* __nl_calloc (size_t n, size_t sz) { return calloc (n, sz); }
void* __nl_realloc (void* p, size_t n) { return realloc (p, n); }
#endif

void* _malloc_r (struct _reent* r, size_t n)
{
  void* p = malloc (n);
  if (p == NULL)
    r->_errno = ENOMEM;
  return p;
}
void _free_r (struct _reent* r, void* p)
{
  (void)r;
  free (p);
}
void* _calloc_r (struct _reent* r, size_t n, size_t sz)
{
  void* p = calloc (n, sz);
  if (p == NULL)
    r->_errno = ENOMEM;
  return p;
}
void* _realloc_r (struct _reent* r, void* p, size_t n)
{
  void* q = realloc (p, n);
  if (q == NULL && n != 0u)
    r->_errno = ENOMEM;
  return q;
}
/* The OS's blocks are 8-byte aligned: a larger alignment is not given. */
void* _memalign_r (struct _reent* r, size_t align, size_t n)
{
  if (align > 8u)
    {
      r->_errno = ENOMEM;
      return NULL;
    }
  return _malloc_r (r, n);
}

/* The OS's heap has no statistics or tuning: mallinfo is all zeros. */
struct mallinfo _mallinfo_r (struct _reent* r)
{
  (void)r;
  struct mallinfo m;
  memset (&m, 0, sizeof m);
  return m;
}
void _malloc_stats_r (struct _reent* r) { (void)r; }
int _malloc_trim_r (struct _reent* r, size_t pad) { (void)r; (void)pad; return 0; }
int _mallopt_r (struct _reent* r, int p, int v) { (void)r; (void)p; (void)v; return 0; }

/* errno: what runs the app gives (the OS's, per thread; a guest
 * supervisor's), as the app's: newlib's own __errno is left out. On ARM
 * newlib calls this one (its calls are short, this long). */
#if defined(__arm__)
int*
__nl_errno (void)
{
  return __errno ();
}
#endif

/* ---- files and pipes: the OS's descriptors (call (), unix_abi.h) ---- */

static int
ret (int32_t r)
{
  if (r >= 0)
    return r;
  errno = -r; /* newlib's numbers are the same */
  return -1;
}

static int
is_tty (int fd)
{
  return SYS->call (U_CALL_FSIZE, (uint32_t)fd, 0u, 0u) == -U_ENOTTY;
}

int
_open (const char* name, int flags, int mode)
{
  (void)mode;
  if (name == NULL)
    return ret (-EFAULT);
  uint32_t f = (uint32_t)flags & 3u;
  f |= (flags & O_CREAT) ? U_O_CREAT : 0u;
  f |= (flags & O_TRUNC) ? U_O_TRUNC : 0u;
  f |= (flags & O_APPEND) ? U_O_APPEND : 0u;
  f |= (flags & O_EXCL) ? U_O_EXCL : 0u;
  return ret (SYS->call (U_CALL_OPEN, (uint32_t)(uintptr_t)name, f, 0u));
}

int
_close (int fd)
{
  return ret (SYS->call (U_CALL_CLOSE, (uint32_t)fd, 0u, 0u));
}

int
pipe (int fd[2])
{
  return ret (SYS->call (U_CALL_PIPE, (uint32_t)(uintptr_t)fd, 0u, 0u));
}

/* ---- the terminal ---- */

/* A line at a time, as a cooked terminal: echo, backspace; Enter (CR or
 * LF) ends the line, given as "\n"; Ctrl-D on an empty line: end of file. */
static int
tty_read (char* p, int n)
{
  int k = 0;
  while (k < n)
    {
      int c = SYS->getc ();
      if (c < 0)
        break; /* killed */
      if (c == 4 && k == 0)
        break;
      if (c == '\r' || c == '\n')
        {
          SYS->puts ("\r\n");
          p[k++] = '\n';
          break;
        }
      if (c == 8 || c == 127)
        {
          if (k > 0)
            {
              k--;
              SYS->puts ("\b \b");
            }
          continue;
        }
      char e[2] = { (char)c, '\0' };
      SYS->puts (e);
      p[k++] = (char)c;
    }
  return k;
}

int
_write (int fd, const void* buf, size_t n)
{
  return ret (SYS->call (U_CALL_WRITE, (uint32_t)fd, (uint32_t)(uintptr_t)buf, n));
}

int
_read (int fd, void* buf, size_t n)
{
  if (fd == 0 && is_tty (0))
    return tty_read ((char*)buf, (int)n);
  return ret (SYS->call (U_CALL_READ, (uint32_t)fd, (uint32_t)(uintptr_t)buf, n));
}

off_t
_lseek (int fd, off_t off, int whence)
{
  return (off_t)ret (SYS->call (U_CALL_LSEEK, (uint32_t)fd, (uint32_t)off, (uint32_t)whence));
}

int
_fstat (int fd, struct stat* st)
{
  memset (st, 0, sizeof *st);
  const int32_t r = SYS->call (U_CALL_FSIZE, (uint32_t)fd, 0u, 0u);
  if (r == -U_ENOTTY)
    st->st_mode = S_IFCHR;
  else if (r == -U_ESPIPE)
    st->st_mode = S_IFIFO;
  else if (r < 0)
    return ret (r);
  else
    {
      st->st_mode    = S_IFREG | 0644;
      st->st_size    = (off_t)r;
      st->st_blksize = 512;
    }
  return 0;
}

int
_isatty (int fd)
{
  if (is_tty (fd))
    return 1;
  errno = ENOTTY;
  return 0;
}

int
_stat (const char* name, struct stat* st)
{
  int fd = _open (name, O_RDONLY, 0);
  if (fd < 0)
    return -1;
  int r = _fstat (fd, st);
  _close (fd);
  return r;
}

/* ---- the process ---- */

void
_exit (int code)
{
  __unix_exit (code);
}

int
_getpid (void)
{
  return (int)SYS->getpid ();
}

/* A signal to itself (abort, raise): the process ends, 128 + the signal. */
int
_kill (int pid, int sig)
{
  if (pid == _getpid ())
    __unix_exit (128 + sig);
  errno = ESRCH;
  return -1;
}

/* No memory past what the OS's heap gives. */
void*
_sbrk (ptrdiff_t incr)
{
  (void)incr;
  errno = ENOMEM;
  return (void*)-1;
}

/* What the OS has not got. */
static int
nosys (void)
{
  errno = ENOSYS;
  return -1;
}
int _unlink (const char* n)
{
  return ret (SYS->call (U_CALL_UNLINK, (uint32_t)(uintptr_t)n, 0u, 0u));
}
int _link (const char* a, const char* b) { (void)a; (void)b; return nosys (); }
int _mkdir (const char* n, mode_t m) { (void)n; (void)m; return nosys (); }
int _fork (void) { return nosys (); }
int _execve (const char* n, char* const a[], char* const e[])
{
  (void)n; (void)a; (void)e;
  return nosys ();
}
int _wait (int* s) { (void)s; return nosys (); }
int _fcntl (int fd, int cmd, int arg) { (void)fd; (void)cmd; (void)arg; return nosys (); }
int _getentropy (void* b, size_t n) { (void)b; (void)n; return nosys (); }
int _gettimeofday (struct timeval* tv, void* tz) { (void)tv; (void)tz; return nosys (); }

clock_t
_times (struct tms* t)
{
  (void)t;
  errno = ENOSYS;
  return (clock_t)-1;
}

int
sigprocmask (int how, const void* set, void* old)
{
  (void)how;
  (void)set;
  (void)old;
  return 0;
}

/* Named by newlib-nano's objects but not in it: regular expressions (glob,
 * wordexp), swprintf (wide strftime) and the Japanese code pages. */
int regcomp (void* re, const char* p, int fl) { (void)re; (void)p; (void)fl; return 12; /* REG_ESPACE */ }
int regexec (const void* re, const char* s, size_t n, void* m, int fl)
{
  (void)re; (void)s; (void)n; (void)m; (void)fl;
  return 1; /* REG_NOMATCH */
}
void regfree (void* re) { (void)re; }
int swprintf (void* s, size_t n, const void* f, ...) { (void)s; (void)n; (void)f; return -1; }
int _jp2uc_l (int c, void* l) { (void)l; return c; }
int _uc2jp_l (int c, void* l) { (void)l; return c; }

/* __libc_init_array / __libc_fini_array are not used (the OS runs the
 * constructors): their bounds are empty. */
void _init (void) {}
void _fini (void) {}
__asm__ (".section .rodata.nl_init_bounds,\"a\"\n"
         ".global __preinit_array_start\n.global __preinit_array_end\n"
         ".global __init_array_start\n.global __init_array_end\n"
         ".global __fini_array_start\n.global __fini_array_end\n"
         "__preinit_array_start:\n__preinit_array_end:\n"
         "__init_array_start:\n__init_array_end:\n"
         "__fini_array_start:\n__fini_array_end:\n"
         ".previous\n");

/* At the process's end (the library's destructor): what stdio still holds.
 * The OS closes the files left open. */
__attribute__ ((destructor)) static void
nl_end (void)
{
  fflush (NULL);
}
#endif /* !__linux__ */
