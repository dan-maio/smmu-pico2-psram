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
 *   fd 3...    files of the SD card's root folder, read whole at open and
 *              written whole at close (fflush/fclose): at most kFiles open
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

/* ---- files: the whole file in a heap buffer while it is open ---- */

enum { kFiles = 8, kFirstFd = 3 };

typedef struct
{
  char     name[64];
  uint8_t* buf;
  uint32_t len, cap, pos;
  int      flags;
  int      dirty;
  int      used;
} nl_file_t;

static nl_file_t s_files[kFiles];

static nl_file_t*
file_of (int fd)
{
  if (fd < kFirstFd || fd >= kFirstFd + kFiles || !s_files[fd - kFirstFd].used)
    return NULL;
  return &s_files[fd - kFirstFd];
}

static int
file_grow (nl_file_t* f, uint32_t need)
{
  if (need <= f->cap)
    return 0;
  uint32_t cap = f->cap ? f->cap : 512u;
  while (cap < need)
    cap *= 2u;
  uint8_t* b = (uint8_t*)realloc (f->buf, cap);
  if (b == NULL)
    return -1;
  f->buf = b;
  f->cap = cap;
  return 0;
}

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

/* Read the whole file: a buffer that doubles until the file fits. */
static int
file_load (nl_file_t* f)
{
  uint32_t cap = 1024u;
  for (;;)
    {
      if (file_grow (f, cap) != 0)
        return -ENOMEM;
      uint32_t got = 0u;
      int      r   = SYS->read_file (f->name, f->buf, f->cap, &got);
      if (r == -2)
        return -ENOENT;
      if (r != 0)
        return -EIO;
      if (got < f->cap)
        {
          f->len = got;
          return 0;
        }
      cap = f->cap * 2u;
    }
}

static int
file_flush (nl_file_t* f)
{
  if (!f->dirty)
    return 0;
  if (SYS->write_file (f->name, f->buf ? f->buf : (const uint8_t*)"", f->len) != 0)
    return -EIO;
  f->dirty = 0;
  return 0;
}

int
_open (const char* name, int flags, int mode)
{
  (void)mode;
  int i = 0;
  while (i < kFiles && s_files[i].used)
    i++;
  if (i == kFiles)
    {
      errno = EMFILE;
      return -1;
    }
  if (name == NULL || strlen (name) >= sizeof s_files[i].name)
    {
      errno = ENAMETOOLONG;
      return -1;
    }
  nl_file_t* f = &s_files[i];
  memset (f, 0, sizeof *f);
  strcpy (f->name, name);
  f->flags = flags;
  int r    = (flags & O_TRUNC) ? -ENOENT : file_load (f);
  if (r == -ENOENT && (flags & O_CREAT))
    {
      f->len   = 0u;
      f->dirty = 1; /* created even if nothing is written */
      r        = 0;
    }
  else if (r == 0 && (flags & O_CREAT) && (flags & O_EXCL))
    r = -EEXIST;
  if (r != 0)
    {
      free (f->buf);
      f->buf = NULL;
      errno  = -r;
      return -1;
    }
  f->used = 1;
  return kFirstFd + i;
}

int
_close (int fd)
{
  if (fd >= 0 && fd < kFirstFd)
    return 0;
  nl_file_t* f = file_of (fd);
  if (f == NULL)
    {
      errno = EBADF;
      return -1;
    }
  int r = file_flush (f);
  free (f->buf);
  memset (f, 0, sizeof *f);
  if (r != 0)
    {
      errno = -r;
      return -1;
    }
  return 0;
}

/* ---- the terminal ---- */

static int
tty_write (const char* p, int n)
{
  char chunk[65];
  int  done = 0;
  while (done < n)
    {
      int k = 0;
      while (k < 64 && done < n)
        {
          char c = p[done++];
          if (c != '\0') /* puts stops at a NUL: drop it */
            chunk[k++] = c;
        }
      chunk[k] = '\0';
      SYS->puts (chunk);
    }
  return n;
}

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
  if (fd == 1 || fd == 2)
    return tty_write ((const char*)buf, (int)n);
  nl_file_t* f = file_of (fd);
  if (f == NULL || (f->flags & O_ACCMODE) == O_RDONLY)
    {
      errno = EBADF;
      return -1;
    }
  if (f->flags & O_APPEND)
    f->pos = f->len;
  if (file_grow (f, f->pos + (uint32_t)n) != 0)
    {
      errno = ENOSPC;
      return -1;
    }
  if (f->pos > f->len)
    memset (f->buf + f->len, 0, f->pos - f->len);
  memcpy (f->buf + f->pos, buf, n);
  f->pos += (uint32_t)n;
  if (f->pos > f->len)
    f->len = f->pos;
  f->dirty = 1;
  return (int)n;
}

int
_read (int fd, void* buf, size_t n)
{
  if (fd == 0)
    return tty_read ((char*)buf, (int)n);
  nl_file_t* f = file_of (fd);
  if (f == NULL || (f->flags & O_ACCMODE) == O_WRONLY)
    {
      errno = EBADF;
      return -1;
    }
  uint32_t left = f->pos < f->len ? f->len - f->pos : 0u;
  uint32_t k    = (uint32_t)n < left ? (uint32_t)n : left;
  memcpy (buf, f->buf + f->pos, k);
  f->pos += k;
  return (int)k;
}

off_t
_lseek (int fd, off_t off, int whence)
{
  nl_file_t* f = file_of (fd);
  if (f == NULL)
    {
      errno = (fd >= 0 && fd < kFirstFd) ? ESPIPE : EBADF;
      return -1;
    }
  long base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (long)f->pos : (long)f->len;
  long p    = base + (long)off;
  if (p < 0 || (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END))
    {
      errno = EINVAL;
      return -1;
    }
  f->pos = (uint32_t)p;
  return (off_t)p;
}

int
_fstat (int fd, struct stat* st)
{
  memset (st, 0, sizeof *st);
  if (fd >= 0 && fd < kFirstFd)
    {
      st->st_mode = S_IFCHR;
      return 0;
    }
  nl_file_t* f = file_of (fd);
  if (f == NULL)
    {
      errno = EBADF;
      return -1;
    }
  st->st_mode    = S_IFREG | 0644;
  st->st_size    = (off_t)f->len;
  st->st_blksize = 512;
  return 0;
}

int
_isatty (int fd)
{
  if (fd >= 0 && fd < kFirstFd)
    return 1;
  errno = file_of (fd) ? ENOTTY : EBADF;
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
int _unlink (const char* n) { (void)n; return nosys (); }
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

/* At the process's end (the library's destructor): what stdio still holds,
 * and the files left open. */
__attribute__ ((destructor)) static void
nl_end (void)
{
  fflush (NULL);
  for (int i = 0; i < kFiles; ++i)
    if (s_files[i].used)
      (void)_close (kFirstFd + i);
}
#endif /* !__linux__ */
